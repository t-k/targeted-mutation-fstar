#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <strings.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include "tmt_simd_scan.h"

char *tmt_read_file(const char *path, size_t *out_len) {
  FILE *fp = fopen(path, "rb");
  if (!fp) return NULL;
  if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
  long sz = ftell(fp);
  if (sz < 0) { fclose(fp); return NULL; }
  if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
  char *buf = (char *)malloc((size_t)sz + 1);
  if (!buf) { fclose(fp); return NULL; }
  size_t n = fread(buf, 1, (size_t)sz, fp);
  bool read_err = ferror(fp) != 0;
  fclose(fp);
  if (read_err || n != (size_t)sz) {
    free(buf);
    return NULL;
  }
  buf[n] = '\0';
  if (out_len) *out_len = n;
  return buf;
}

bool tmt_write_file(const char *path, const char *data, size_t len) {
  FILE *fp = fopen(path, "wb");
  if (!fp) return false;
  size_t w = fwrite(data, 1, len, fp);
  int rc = fclose(fp);
  return w == len && rc == 0;
}

char *tmt_read_stream_all(FILE *fp, size_t max_bytes, size_t *out_len, bool *overflow_out) {
  if (out_len) *out_len = 0;
  if (overflow_out) *overflow_out = false;
  if (!fp || max_bytes == 0) return NULL;
  size_t cap = 4096;
  if (cap > max_bytes + 1) cap = max_bytes + 1;
  char *buf = (char *)malloc(cap);
  if (!buf) return NULL;
  size_t len = 0;
  for (;;) {
    if (len + 1 >= cap) {
      if (len >= max_bytes) {
        char probe = 0;
        bool more = fread(&probe, 1, 1, fp) > 0;
        if (more || ferror(fp)) {
          if (overflow_out) *overflow_out = more;
          free(buf);
          return NULL;
        }
        break;
      }
      size_t ncap = cap * 2;
      if (ncap < cap || ncap > max_bytes + 1) ncap = max_bytes + 1;
      char *nb = (char *)realloc(buf, ncap);
      if (!nb) { free(buf); return NULL; }
      buf = nb;
      cap = ncap;
    }
    size_t want = cap - 1 - len;
    size_t n = fread(buf + len, 1, want, fp);
    len += n;
    if (n == 0) {
      if (ferror(fp)) { free(buf); return NULL; }
      break;
    }
  }
  buf[len] = '\0';
  if (out_len) *out_len = len;
  return buf;
}

bool tmt_file_exists(const char *path) {
  struct stat st;
  return path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool tmt_dir_exists(const char *path) {
  struct stat st;
  return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool tmt_mkdir_p(const char *path) {
  if (!path || !path[0]) return false;
  char tmp[TMT_MAX_PATH];
  size_t len = strlen(path);
  if (len >= sizeof(tmp)) return false;
  memcpy(tmp, path, len + 1);
  if ((tmp[len - 1] == '/' || tmp[len - 1] == '\\') && len > 1) tmp[len - 1] = '\0';
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/' || *p == '\\') {
#ifdef _WIN32
      if (p == tmp + 2 && tmp[1] == ':') continue;
      *p = '\0';
      if (_mkdir(tmp) != 0 && errno != EEXIST) return false;
      *p = '\\';
#else
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
      *p = '/';
#endif
    }
  }
#ifdef _WIN32
  if (_mkdir(tmp) != 0 && errno != EEXIST) return false;
#else
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
#endif
  return true;
}

bool tmt_copy_file(const char *src, const char *dst) {
  size_t len = 0;
  char *data = tmt_read_file(src, &len);
  if (!data) return false;
  bool ok = tmt_write_file(dst, data, len);
  free(data);
#ifndef _WIN32
  if (ok) {
    struct stat st;
    if (stat(src, &st) == 0) {
      chmod(dst, st.st_mode & 0777);
    }
  }
#endif
  return ok;
}

void tmt_rm_rf(const char *path) {
  if (!path || !path[0] || strcmp(path, "/") == 0) return;
#ifdef _WIN32
  DWORD attr = GetFileAttributesA(path);
  if (attr == INVALID_FILE_ATTRIBUTES) return;
  if (attr & FILE_ATTRIBUTE_DIRECTORY) {
    char pat[TMT_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char child[TMT_MAX_PATH];
        snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
        tmt_rm_rf(child);
      } while (FindNextFileA(h, &fd));
      FindClose(h);
    }
    RemoveDirectoryA(path);
  } else {
    DeleteFileA(path);
  }
#else
  struct stat st;
  if (lstat(path, &st) != 0) return;
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path);
    if (d) {
      struct dirent *ent;
      while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[TMT_MAX_PATH];
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        tmt_rm_rf(child);
      }
      closedir(d);
    }
    rmdir(path);
  } else {
    unlink(path);
  }
#endif
}

double tmt_now_ms(void) {
#ifdef _WIN32
  return (double)GetTickCount64();
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
}

uint64_t tmt_fnv1a64_init(void) {
  return 14695981039346656037ULL;
}

uint64_t tmt_fnv1a64_update(uint64_t h, const char *data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    h ^= (uint8_t)data[i];
    h *= 1099511628211ULL;
  }
  return h;
}

uint64_t tmt_fnv1a64(const char *data, size_t len) {
  return tmt_fnv1a64_update(tmt_fnv1a64_init(), data, len);
}

const char *tmt_rule_name(uint32_t rule_id) {
  switch (rule_id) {
    case 1: return "mach-cmp-boundary/v1";
    case 2: return "infix-cmp-boundary/v1";
    case 3: return "equality-negation/v1";
    case 4: return "boolean-op-swap/v1";
    case 5: return "boolean-literal-flip/v1";
    case 6: return "mach-arith-swap/v1";
    case 7: return "int-literal-threshold/v1";
    case 8: return "bitwise-op-swap/v1";
    case 9: return "unary-not-drop/v1";
    case 10: return "option-constructor/v1";
    case 11: return "minmax-swap/v1";
    case 12: return "seq-list-boundary/v1";
    case 13: return "cmp-negation/v1";
    case 14: return "mach-arith-alt/v1";
    case 15: return "infix-arith-swap/v1";
    case 16: return "int-literal-zero/v1";
    case 17: return "if-cond-negate/v1";
    case 18: return "boolean-rhs-negate/v1";
    default: return "unknown-rule/v1";
  }
}

void tmt_short_rule_name(const char *rule_name, char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (!rule_name) { out[0] = '\0'; return; }
  const char *slash = strchr(rule_name, '/');
  size_t len = slash ? (size_t)(slash - rule_name) : strlen(rule_name);
  if (len >= cap) len = cap - 1;
  memcpy(out, rule_name, len);
  out[len] = '\0';
}

bool tmt_is_valid_rule_name(const char *name) {
  if (!name || !name[0]) return false;
  for (uint32_t r = 1; r <= 18; r++) {
    if (strcmp(name, tmt_rule_name(r)) == 0) return true;
  }
  return false;
}

bool tmt_rule_is_full_only_name(const char *name) {
  if (!name || !name[0]) return false;
  for (uint32_t r = 13; r <= 18; r++) {
    if (strcmp(name, tmt_rule_name(r)) == 0) return true;
  }
  return false;
}

static size_t levenshtein_small(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b);
  if (la > 63) la = 63;
  if (lb > 63) lb = 63;
  size_t prev[64], cur[64];
  for (size_t j = 0; j <= lb; j++) prev[j] = j;
  for (size_t i = 1; i <= la; i++) {
    cur[0] = i;
    for (size_t j = 1; j <= lb; j++) {
      size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
      size_t d = prev[j] + 1;
      size_t ins = cur[j - 1] + 1;
      size_t sub = prev[j - 1] + cost;
      size_t m = d < ins ? d : ins;
      cur[j] = m < sub ? m : sub;
    }
    memcpy(prev, cur, (lb + 1) * sizeof(size_t));
  }
  return prev[lb];
}

const char *tmt_suggest_rule_name(const char *input) {
  if (!input || !input[0]) return NULL;
  const char *best = NULL;
  size_t best_dist = 6; /* threshold: distance <= 5 */
  for (uint32_t r = 1; r <= 18; r++) {
    const char *rn = tmt_rule_name(r);
    size_t d = levenshtein_small(input, rn);
    if (d < best_dist) {
      best_dist = d;
      best = rn;
    }
    /* Also compare against versionless prefix (e.g. "mach-cmp-boundary") */
    const char *slash = strchr(rn, '/');
    if (slash) {
      char base[64];
      size_t bl = (size_t)(slash - rn);
      if (bl >= sizeof(base)) bl = sizeof(base) - 1;
      memcpy(base, rn, bl);
      base[bl] = '\0';
      size_t db = levenshtein_small(input, base);
      if (db < best_dist) {
        best_dist = db;
        best = rn;
      }
    }
  }
  return best;
}

const char *tmt_suggest_option_name(const char *input) {
  if (!input || input[0] != '-' || !input[1]) return NULL;
  static const char *const all_opts[] = {
    "-h", "--help", "-V", "--version", "-q", "--quiet", "--verbose",
    "-I", "--include", "-j", "--concurrency",
    "--list", "--list-rules", "--proof-only", "--no-config",
    "--audit-ignores", "--clean-created", "--markdown-summary", "--test-timeout-as-killed",
    "--fast-fn", "--no-fast-stage", "--pal-equivalence", "--sanity-check-test-cmd",
    "--include-specs", "--fail-on-gaps", "--no-fail-on-gaps", "--fail-on-spec-gaps",
    "--fail-on-timeout", "--min-completion-rate", "--require-candidates",
    "--check-dependents", "--retest", "--report-only", "--replace-baseline",
    "--checkpoint-input", "--checkpoint-env", "--fstar", "--krml",
    "--cache-dir", "--fstar-args", "--test-cmd", "--test-mode",
    "--after-abnormal-exit", "--after-failed-trial",
    "--c-file", "--c-test-cmd", "--z3rlimit", "--timeout",
    "--baseline-timeout", "--kill-grace", "--exclude",
    "--checkpoint-reset-on-mismatch", "--mutators", "--profile",
    "--fn", "--since", "--baseline", "--baseline-in", "--write-baseline",
    "--checkpoint", "--skip-killed-from", "--sample-prior-killed", "--exclude-rule", "--only-rule",
    "--lines", "--shard", "--format", "--from"
  };
  const char *best = NULL;
  size_t best_dist = 4; /* threshold: distance <= 3 */
  size_t n = sizeof(all_opts) / sizeof(all_opts[0]);
  for (size_t i = 0; i < n; i++) {
    size_t d = levenshtein_small(input, all_opts[i]);
    if (d < best_dist) {
      best_dist = d;
      best = all_opts[i];
    }
  }
  return best;
}

void tmt_print_rules(FILE *out) {
  fprintf(out, "Targeted mutation rules (--mutators targeted, default):\n");
  for (uint32_t r = 1; r <= 12; r++) {
    fprintf(out, "  %s\n", tmt_rule_name(r));
  }
  fprintf(out, "Additional conventional rules (--mutators full):\n");
  for (uint32_t r = 13; r <= 18; r++) {
    fprintf(out, "  %s\n", tmt_rule_name(r));
  }
}

bool tmt_check_executable_available(const char *exe, char *resolved, char *err, size_t err_cap) {
  if (!exe || !exe[0]) {
    snprintf(err, err_cap, "F* executable is not configured; pass --fstar PATH or set FSTAR_EXE");
    return false;
  }
#ifdef _WIN32
  char found[TMT_MAX_PATH];
  DWORD len = SearchPathA(NULL, exe, ".exe", (DWORD)sizeof(found), found, NULL);
  if ((len && len < sizeof(found)) || _access(exe, 0) == 0) {
    if (resolved) snprintf(resolved, TMT_MAX_PATH, "%s", len && len < sizeof(found) ? found : exe);
    return true;
  }
  snprintf(err, err_cap, "F* executable '%s' not found; pass --fstar PATH or set FSTAR_EXE", exe);
  return false;
#else
  if (strchr(exe, '/') != NULL) {
    if (access(exe, X_OK) == 0 && tmt_file_exists(exe)) {
      if (resolved) snprintf(resolved, TMT_MAX_PATH, "%s", exe);
      return true;
    }
    snprintf(err, err_cap,
             "F* executable '%s' not found or not executable; pass --fstar PATH or set FSTAR_EXE",
             exe);
    return false;
  }
  const char *path_env = getenv("PATH");
  if (path_env) {
    const char *p = path_env;
    for (;;) {
      const char *colon = strchr(p, ':');
      size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
      if (dlen + strlen(exe) + 2 <= TMT_MAX_PATH) {
        char cand[TMT_MAX_PATH];
        if (dlen) snprintf(cand, sizeof(cand), "%.*s/%s", (int)dlen, p, exe);
        else snprintf(cand, sizeof(cand), "%s", exe);
        if (access(cand, X_OK) == 0 && tmt_file_exists(cand)) {
          if (resolved) snprintf(resolved, TMT_MAX_PATH, "%s", cand);
          return true;
        }
      }
      if (!colon) break;
      p = colon + 1;
    }
  }
  snprintf(err, err_cap,
           "F* executable '%s' not found in PATH or docs.local/toolchains/fstar/bin/fstar.exe; "
           "pass --fstar PATH or set FSTAR_EXE",
           exe);
  return false;
#endif
}

void tmt_normalize_display_path(const char *work_root, const char *path, char *out, size_t cap) {
#ifdef _WIN32
  char real_root[TMT_MAX_PATH], real_path[TMT_MAX_PATH];
  if (work_root && work_root[0] &&
      _fullpath(real_root, work_root, sizeof(real_root)) &&
      _fullpath(real_path, path, sizeof(real_path))) {
    size_t rlen = strlen(real_root);
    if (_strnicmp(real_path, real_root, rlen) == 0 &&
        (real_path[rlen] == '\\' || real_path[rlen] == '/')) {
      snprintf(out, cap, "%s", real_path + rlen + 1);
    } else {
      snprintf(out, cap, "%s", real_path);
    }
    for (char *p = out; *p; p++) { if (*p == '\\') *p = '/'; }
    return;
  }
#else
  char real_root[PATH_MAX], real_path[PATH_MAX];
  if (work_root && work_root[0] && realpath(work_root, real_root) && realpath(path, real_path)) {
    size_t rlen = strlen(real_root);
    if (strncmp(real_path, real_root, rlen) == 0 && real_path[rlen] == '/') {
      snprintf(out, cap, "%s", real_path + rlen + 1);
      return;
    }
    snprintf(out, cap, "%s", real_path);
    return;
  }
#endif
  const char *s = path;
  while (strncmp(s, "./", 2) == 0 || strncmp(s, ".\\", 2) == 0) s += 2;
  snprintf(out, cap, "%s", s);
  for (char *p = out; *p; p++) { if (*p == '\\') *p = '/'; }
}

void tmt_extract_module_name(const char *src, size_t len, char *out, size_t cap) {
  out[0] = '\0';
  size_t i = 0;
  while (i < len) {
    size_t ls = i;
    while (i < len && src[i] != '\n') i++;
    size_t le = i;
    if (i < len) i++;
    if (le - ls > 7 && strncmp(src + ls, "module ", 7) == 0) {
      size_t p = ls + 7;
      while (p < le && (src[p] == ' ' || src[p] == '\t')) p++;
      size_t start = p;
      while (p < le && (isalnum((unsigned char)src[p]) || src[p] == '_' || src[p] == '.')) p++;
      if (p > start) {
        size_t n = p - start;
        if (n >= cap) n = cap - 1;
        memcpy(out, src + start, n);
        out[n] = '\0';
        return;
      }
    }
  }
}

static bool match_kw_at(const char *s, size_t len, size_t pos, const char *kw) {
  size_t klen = strlen(kw);
  if (pos + klen > len) return false;
  if (memcmp(s + pos, kw, klen) != 0) return false;
  if (pos + klen < len && (isalnum((unsigned char)s[pos + klen]) || s[pos + klen] == '_' || s[pos + klen] == '\'')) return false;
  return true;
}

static size_t declaration_name_start(const char *src, size_t start, size_t end, bool allow_fn) {
  static const char *const modifiers[] = {"private", "inline_for_extraction", "noextract", "unfold"};
  size_t p = start;
  for (;;) {
    size_t i = 0;
    while (i < sizeof(modifiers) / sizeof(modifiers[0]) &&
           !match_kw_at(src, end, p, modifiers[i])) i++;
    if (i == sizeof(modifiers) / sizeof(modifiers[0])) break;
    p += strlen(modifiers[i]);
    while (p < end && (src[p] == ' ' || src[p] == '\t')) p++;
  }
  if (allow_fn && match_kw_at(src, end, p, "fn")) p += 2;
  else if (match_kw_at(src, end, p, "let")) p += 3;
  else return end;
  while (p < end && (src[p] == ' ' || src[p] == '\t')) p++;
  if (match_kw_at(src, end, p, "rec")) p += 3;
  while (p < end && (src[p] == ' ' || src[p] == '\t')) p++;
  return p;
}

void tmt_find_enclosing_fn(const char *src, size_t len, size_t offset, char *out, size_t cap) {
  out[0] = '\0';
  if (offset > len) offset = len;
  size_t pos = 0;
  while (pos <= offset && pos < len) {
    size_t ls = pos;
    while (pos < len && src[pos] != '\n') pos++;
    size_t le = pos;
    if (pos < len) pos++;
    if (ls > offset) break;

    size_t p = declaration_name_start(src, ls, le, true);
    if (p < le) {
      size_t ns = p;
      while (p < le && (isalnum((unsigned char)src[p]) || src[p] == '_' || src[p] == '\'')) p++;
      if (p > ns) {
        size_t n = p - ns;
        if (n >= cap) n = cap - 1;
        memcpy(out, src + ns, n);
        out[n] = '\0';
      }
    }
  }
}

bool tmt_file_index_build(tmt_file_index *idx, const char *src, size_t len) {
  memset(idx, 0, sizeof(*idx));
  idx->src = src;
  idx->len = len;
  if (!src) return true;

  /* 1. SIMD-accelerated line start indexing (16 bytes/cycle via NEON / SSE2) */
  size_t lcap = (len / 32) + 64;
  uint32_t *ls = (uint32_t *)malloc(lcap * sizeof(uint32_t));
  if (!ls) return false;
  size_t lcnt = tmt_simd_index_lines((const uint8_t *)src, len, ls, lcap);
  while (lcnt == lcap && lcap < len + 2) {
    lcap *= 2;
    uint32_t *nls = (uint32_t *)realloc(ls, lcap * sizeof(uint32_t));
    if (!nls) { free(ls); return false; }
    ls = nls;
    lcnt = tmt_simd_index_lines((const uint8_t *)src, len, ls, lcap);
  }
  idx->line_starts = ls;
  idx->line_count = lcnt;

  /* 2. Single O(lines) pass over column-1 line starts to record all top-level fn/let declarations */
  size_t fcap = 64;
  tmt_fn_entry *fns = (tmt_fn_entry *)malloc(fcap * sizeof(tmt_fn_entry));
  if (!fns) { free(ls); idx->line_starts = NULL; return false; }
  size_t fcnt = 0;

  for (size_t li = 0; li < lcnt; li++) {
    size_t lstart = ls[li];
    size_t lend = (li + 1 < lcnt) ? (size_t)ls[li + 1] : len;
    if (lstart >= len) break;
    /* Fast reject: top-level declarations start with lowercase ASCII at col 1 */
    unsigned char c0 = (unsigned char)src[lstart];
    if (c0 != 'f' && c0 != 'l' && c0 != 'p' && c0 != 'i' && c0 != 'n' && c0 != 'u') continue;

    size_t p = declaration_name_start(src, lstart, lend, true);
    size_t ns = p;
    while (p < lend && (isalnum((unsigned char)src[p]) || src[p] == '_' || src[p] == '\'')) p++;
    if (p > ns) {
      if (fcnt >= fcap) {
        fcap *= 2;
        tmt_fn_entry *nfns = (tmt_fn_entry *)realloc(fns, fcap * sizeof(tmt_fn_entry));
        if (!nfns) break;
        fns = nfns;
      }
      fns[fcnt].offset = (uint32_t)lstart;
      size_t n = p - ns;
      if (n >= sizeof(fns[fcnt].name)) n = sizeof(fns[fcnt].name) - 1;
      memcpy(fns[fcnt].name, src + ns, n);
      fns[fcnt].name[n] = '\0';
      fcnt++;
    }
  }
  idx->fns = fns;
  idx->fn_count = fcnt;
  return true;
}

typedef struct {
  const char *start;
  size_t len;
} pal_token;

static pal_token pal_next_token(const char **cursor, const char *end) {
  while (*cursor < end && isspace((unsigned char)**cursor)) ++*cursor;
  const char *start = *cursor;
  if (*cursor < end) {
    if (isalnum((unsigned char)**cursor) || **cursor == '_') {
      do { ++*cursor; }
      while (*cursor < end && (isalnum((unsigned char)**cursor) || **cursor == '_' ||
                               **cursor == '.' || **cursor == '\''));
    } else {
      ++*cursor;
    }
  }
  return (pal_token){start, (size_t)(*cursor - start)};
}

static bool pal_token_is(pal_token tok, const char *text, size_t len) {
  return tok.len == len && memcmp(tok.start, text, len) == 0;
}

#define PAL_TOKEN_IS(tok, literal) pal_token_is(tok, literal, sizeof(literal) - 1)

static bool pal_size_literal(pal_token tok) {
  if (tok.len < 3 || memcmp(tok.start + tok.len - 2, "sz", 2) != 0) return false;
  for (size_t i = 0; i < tok.len - 2; i++) {
    if (!isdigit((unsigned char)tok.start[i])) return false;
  }
  return true;
}

static bool pal_zero_product(const char *line, const char *end, const char *first, const char *last) {
  const char *next = line;
  for (pal_token t = pal_next_token(&next, end); t.len && t.start < first;
       t = pal_next_token(&next, end)) {
    if (!PAL_TOKEN_IS(t, "(")) continue;
    const char *p = next;
    pal_token lhs = pal_next_token(&p, end);
    if (!pal_size_literal(lhs)) continue;
    if (!PAL_TOKEN_IS(pal_next_token(&p, end), "`") ||
        !PAL_TOKEN_IS(pal_next_token(&p, end), "SizeT.mul") ||
        !PAL_TOKEN_IS(pal_next_token(&p, end), "`")) continue;
    pal_token rhs = pal_next_token(&p, end);
    if (!pal_size_literal(rhs) || !PAL_TOKEN_IS(pal_next_token(&p, end), ")")) continue;
    if ((lhs.start == first && lhs.start + lhs.len == last && PAL_TOKEN_IS(rhs, "0sz")) ||
        (rhs.start == first && rhs.start + rhs.len == last && PAL_TOKEN_IS(lhs, "0sz"))) return true;
  }
  return false;
}

static bool pal_ghost_call(const char *line, const char *end, const char *first) {
  pal_token callee = pal_next_token(&line, end);
  if (!PAL_TOKEN_IS(callee, "array_offset_fits") &&
      !PAL_TOKEN_IS(callee, "Pulse.Lib.C.Palow.Array.array_offset_fits")) return false;
  if (line > first) return false;
  const char *semi = memchr(line, ';', (size_t)(end - line));
  if (!semi || first >= semi) return false;
  line = semi + 1;
  return pal_next_token(&line, end).len == 0;
}

static bool pal_match_boundary(const char *input, const char *end, const char *op, const char *q) {
  pal_token bindings[4] = {{0}};
  while (*q) {
    const char *space = strchr(q, ' ');
    size_t len = space ? (size_t)(space - q) : strlen(q);
    pal_token got = pal_next_token(&input, end);
    if (!got.len) return false;
    if (q[0] == '$') {
      pal_token *binding = &bindings[q[1] - '0'];
      if (!binding->start) {
        if (!(isalpha((unsigned char)got.start[0]) || got.start[0] == '_') ||
            memchr(got.start, '.', got.len)) return false;
        *binding = got;
      } else if (!pal_token_is(got, binding->start, binding->len)) return false;
    } else if (*q == '^') {
      if (!pal_token_is(got, q + 1, len - 1) || got.start + sizeof("SizeT.") - 1 != op)
        return false;
    } else if (*q == '@') {
      if (got.len <= sizeof("UInt64.") - 1 || got.start + sizeof("UInt64.") - 1 != op ||
          (!PAL_TOKEN_IS(got, "UInt64.lt") && !PAL_TOKEN_IS(got, "UInt64.lte") &&
           !PAL_TOKEN_IS(got, "UInt64.gt") && !PAL_TOKEN_IS(got, "UInt64.gte"))) return false;
    } else if (!pal_token_is(got, q, len)) return false;
    if (!space) break;
    q = space + 1;
  }
  return true;
}

bool tmt_equal_endpoints(const tmt_file_index *idx, const TmtPulseTypes_candidate *c) {
  uint32_t row = c->edit.line;
  bool infix = c->rule_id == 2;
  if ((!infix && c->rule_id != 1) || !row || row > idx->line_count) return false;
  const char *line = idx->src + idx->line_starts[row - 1];
  const char *end = idx->src + idx->len;
  const char *op = idx->src + c->edit.first;
  /* Require a complete expression, including the final operand. */
  const char *p = line;
  pal_token t = pal_next_token(&p, end);
  if (infix && !PAL_TOKEN_IS(t, "if")) {
    size_t name = declaration_name_start(idx->src, (size_t)(t.start - idx->src), c->edit.first, false);
    const char *eq = memchr(idx->src + name, '=', c->edit.first - name);
    if (!eq) return false;
    p = eq + 1;
    t = pal_next_token(&p, end);
  }
  if (!PAL_TOKEN_IS(t, "if")) return false;
  t = pal_next_token(&p, end);
  bool parens = infix && PAL_TOKEN_IS(t, "(");
  pal_token a;
  if (infix) {
    a = parens ? pal_next_token(&p, end) : t;
    t = pal_next_token(&p, end);
    if (t.start != op || (!PAL_TOKEN_IS(t, "<") && !PAL_TOKEN_IS(t, ">"))) return false;
    if (p < end && *p == '=') p++;
    /* Only plain integer comparisons, never a suffixed operator such as >=^. */
    if (p != idx->src + c->edit.last) return false;
  } else {
    if (!PAL_TOKEN_IS(t, "U.lt") || t.start + 2 != op) return false;
    if (!strstr(idx->src, "\nmodule U = FStar.UInt64\n")) return false;
    a = pal_next_token(&p, end);
  }
  pal_token b = pal_next_token(&p, end);
  if (parens && !PAL_TOKEN_IS(pal_next_token(&p, end), ")")) return false;
  if (!PAL_TOKEN_IS(pal_next_token(&p, end), "then")) return false;
  const char *arm = p;
  bool nested = !infix && PAL_TOKEN_IS(pal_next_token(&p, end), "(");
  p = arm;
  bool left[2], right[2];
  for (int i = 0; i < 2; i++) {
    if (i && !PAL_TOKEN_IS(pal_next_token(&p, end), "else")) return false;
    if (nested) {
      if (!PAL_TOKEN_IS(pal_next_token(&p, end), "(") ||
          !PAL_TOKEN_IS(pal_next_token(&p, end), "if")) return false;
      pal_token flag = pal_next_token(&p, end);
      if (!flag.len || !isalpha((unsigned char)*flag.start) ||
          !PAL_TOKEN_IS(pal_next_token(&p, end), "then")) return false;
    }
    for (int j = 0; j <= (int)nested; j++) {
      if (j && !PAL_TOKEN_IS(pal_next_token(&p, end), "else")) return false;
      t = pal_next_token(&p, end);
      if (!t.len || !islower((unsigned char)*t.start) || memchr(t.start, '.', t.len)) return false;
      left[i] = pal_token_is(t, a.start, a.len);
      right[i] = pal_token_is(t, b.start, b.len);
      if (!left[i] && !right[i]) return false;
    }
    if (nested && !PAL_TOKEN_IS(pal_next_token(&p, end), ")")) return false;
  }
  if (infix && !TmtPulseInterval_infix_endpoint_flip(*c, left[0], right[0], left[1], right[1]))
    return false;
  for (;;) {
    t = pal_next_token(&p, end);
    if (!PAL_TOKEN_IS(t, "/") || p == end || *p != '/') break;
    while (p < end && *p != '\n') p++;
  }
  if (!t.len) return true;
  if (t.start[-1] != '\n') return false;
  if (!infix) return PAL_TOKEN_IS(t, "let");
  return declaration_name_start(idx->src, (size_t)(t.start - idx->src), idx->len, false) < idx->len;
}

static bool size_value(pal_token t, uint64_t *value) {
  if (!pal_size_literal(t)) return false;
  *value = 0;
  for (size_t i = 0; i < t.len - 2; i++) {
    unsigned digit = (unsigned)(t.start[i] - '0');
    if (*value > (UINT64_MAX - digit) / 10) return false;
    *value = *value * 10 + digit;
  }
  return true;
}

static bool clamped_subtract(const char *line, const char *end, const char *first,
                             uint32_t rule, const char *replacement) {
  if (!PAL_TOKEN_IS(pal_next_token(&line, end), "if") ||
      !PAL_TOKEN_IS(pal_next_token(&line, end), "(") ||
      !PAL_TOKEN_IS(pal_next_token(&line, end), "(")) return false;
  pal_token limit = pal_next_token(&line, end);
  uint64_t upper, result, offset;
  if (!size_value(limit, &upper) || !PAL_TOKEN_IS(pal_next_token(&line, end), "`")) return false;
  pal_token cmp = pal_next_token(&line, end);
  if (!PAL_TOKEN_IS(cmp, "SizeT.lt")) return false;
  if (rule == 7) {
    uint64_t changed;
    if (first != limit.start || !upper ||
        !size_value((pal_token){replacement, strlen(replacement)}, &changed) ||
        changed != upper - 1) return false;
  } else if (first != cmp.start + 6 || strcmp(replacement, "lte")) return false;
  if (!PAL_TOKEN_IS(pal_next_token(&line, end), "`")) return false;
  pal_token var = pal_next_token(&line, end);
  return var.len && isalpha((unsigned char)*var.start) && !memchr(var.start, '.', var.len) &&
         PAL_TOKEN_IS(pal_next_token(&line, end), ")") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), ")") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "{") &&
         size_value(pal_next_token(&line, end), &result) &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "}") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "else") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "{") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "(") &&
         pal_token_is(pal_next_token(&line, end), var.start, var.len) &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "`") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "Pulse.Lib.C.SizeT.sub_wrap") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "`") &&
         size_value(pal_next_token(&line, end), &offset) &&
         PAL_TOKEN_IS(pal_next_token(&line, end), ")") &&
         PAL_TOKEN_IS(pal_next_token(&line, end), "}") &&
         upper >= offset && upper - offset == result;
}

const char *tmt_pal_equivalence_hint(const tmt_file_index *idx, const TmtPulseTypes_candidate *c, const char *replacement) {
  uint32_t row = c->edit.line;
  if (row == 0 || row > idx->line_count) return NULL;
  const char *src = idx->src, *end = src + idx->len;
  const char *line = src + idx->line_starts[row - 1];
  const char *line_end = row < idx->line_count ? src + idx->line_starts[row] : end;
  const char *first = src + c->edit.first;
  const char *last = src + c->edit.last;
  const char *header = strchr(src, '\n');
  if (!header || strncmp(header, "\n(* Generated by pal.", sizeof("\n(* Generated by pal.") - 1) != 0)
    return NULL;

  if ((c->rule_id == 1 || c->rule_id == 7 || c->rule_id == 6) &&
      strstr(header, "\nmodule SizeT = FStar.SizeT\n")) {
    if (c->rule_id == 6 && strcmp(replacement, "div") == 0) {
      for (const char *p = line; p < first; p++)
        if (*p == '(' && pal_match_boundary(p, line_end, first, "( 1sz ` ^SizeT.mul ` 1sz )"))
          return "unit-product";
    } else if ((c->rule_id == 1 || c->rule_id == 7) &&
               clamped_subtract(line, end, first, c->rule_id, replacement))
      return "clamped-subtract-boundary";
  }

  if ((c->rule_id == 7 || c->rule_id == 16) &&
      strstr(header, "\nmodule SizeT = FStar.SizeT\n") &&
      pal_zero_product(line, line_end, first, last)) return "zero-product";

  if (c->rule_id == 1 && strstr(header, "\nmodule UInt64 = FStar.UInt64\n")) {
    /* Match the same-location reload and identical cleanup in both arms. */
    if (row > 1 && pal_match_boundary(src + idx->line_starts[row - 2], end, first,
        "let $0 = uint64_t_read $1 ; if ( ( $2 ` @ ` $0 ) ) "
        "{ let $3 = uint64_t_read $1 ; uint64_t_forget $1 ; uint64_t_stack_free $1 ; $3 } "
        "else { uint64_t_forget $1 ; uint64_t_stack_free $1 ; $2 }")) return "min-max-boundary";
    /* At the boundary, amount = end - start and start + amount = end. */
    if (pal_match_boundary(line, end, first,
        "if ( ( ( $0 ` Pulse.Lib.C.UInt64.sub_wrap ` $1 ) ` @ ` $2 ) ) { $0 } "
        "else { ( $1 ` Pulse.Lib.C.UInt64.add_wrap ` $2 ) }")) return "clamped-add-boundary";
  }

  if (strstr(header, "\nopen Pulse.Lib.C.Palow.Array\n") &&
      pal_ghost_call(line, line_end, first)) return "ghost-call";
  return NULL;
}

void tmt_file_index_free(tmt_file_index *idx) {
  free(idx->line_starts);
  free(idx->fns);
  memset(idx, 0, sizeof(*idx));
}

void tmt_file_index_enclosing_fn(const tmt_file_index *idx, uint32_t offset, char *out, size_t cap) {
  out[0] = '\0';
  if (!idx || idx->fn_count == 0) return;
  /* O(log F) binary search for largest entry with entry.offset <= offset */
  size_t lo = 0, hi = idx->fn_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (idx->fns[mid].offset <= offset) lo = mid + 1;
    else hi = mid;
  }
  if (lo > 0) {
    snprintf(out, cap, "%s", idx->fns[lo - 1].name);
  }
}

void tmt_file_index_source_line(const tmt_file_index *idx, uint32_t line_no, char *out, size_t cap) {
  out[0] = '\0';
  if (!idx || !idx->src || line_no == 0 || line_no > idx->line_count || cap == 0) return;
  size_t i = idx->line_starts[line_no - 1];
  size_t end = (line_no < idx->line_count) ? (size_t)idx->line_starts[line_no] : idx->len;
  while (i < end && (idx->src[i] == ' ' || idx->src[i] == '\t')) i++;
  while (end > i && (idx->src[end - 1] == '\n' || idx->src[end - 1] == '\r')) end--;
  size_t n = end - i;
  if (n >= cap) n = cap - 1;
  memcpy(out, idx->src + i, n);
  out[n] = '\0';
}

static bool rule_token_matches(const char *tok, size_t tok_len, const char *rule_name) {
  if (tok_len == 0) return false;
  size_t rlen = strlen(rule_name);
  if (tok_len == rlen && memcmp(tok, rule_name, rlen) == 0) return true;
  const char *slash = strchr(rule_name, '/');
  if (slash) {
    size_t base_len = (size_t)(slash - rule_name);
    if (tok_len == base_len && memcmp(tok, rule_name, base_len) == 0) return true;
  }
  return false;
}

static bool is_valid_rule_token(const char *tok, size_t tok_len) {
  if (tok_len == 0) return false;
  for (uint32_t r = 1; r <= 18; r++) {
    if (rule_token_matches(tok, tok_len, tmt_rule_name(r))) return true;
  }
  return false;
}

/* Parse qualified ignore token: `rule`, `rule@col`, `rule:repl`, or `rule@col:repl`.
   Returns false if syntax is invalid (e.g. non-numeric @col or empty :repl). */
static bool parse_ignore_token(const char *tok, size_t tok_len,
                               const char **rule_ptr, size_t *rule_len,
                               bool *has_col, uint32_t *col_val,
                               bool *has_repl, const char **repl_ptr, size_t *repl_len) {
  *rule_ptr = tok;
  *rule_len = tok_len;
  *has_col = false;
  *col_val = 0;
  *has_repl = false;
  *repl_ptr = NULL;
  *repl_len = 0;
  if (tok_len == 0) return false;

  const char *colon = (const char *)memchr(tok, ':', tok_len);
  size_t left_len = tok_len;
  if (colon) {
    left_len = (size_t)(colon - tok);
    size_t rlen = tok_len - left_len - 1;
    if (rlen == 0) return false;
    *has_repl = true;
    *repl_ptr = colon + 1;
    *repl_len = rlen;
  }

  const char *at = (const char *)memchr(tok, '@', left_len);
  if (at) {
    size_t rlen = (size_t)(at - tok);
    size_t clen = left_len - rlen - 1;
    if (rlen == 0 || clen == 0) return false;
    uint64_t cv = 0;
    for (size_t i = 0; i < clen; i++) {
      unsigned char ch = (unsigned char)at[1 + i];
      if (!isdigit(ch)) return false;
      cv = cv * 10 + (uint64_t)(ch - '0');
      if (cv > 4294967295ULL) return false;
    }
    if (cv == 0) return false;
    *rule_len = rlen;
    *has_col = true;
    *col_val = (uint32_t)cv;
  } else {
    *rule_len = left_len;
  }
  return *rule_len > 0;
}

static void scan_comment_for_ignore(const char *s, size_t len, const char *rule_name,
                                    uint32_t col, const char *replacement,
                                    bool *found_directive, bool *matched) {
  const char *needle = "tmt:ignore";
  const size_t nlen = 10;
  size_t i = 0;
  while (i + nlen <= len) {
    if (memcmp(s + i, needle, nlen) == 0) {
      *found_directive = true;
      size_t j = i + nlen;
      if (j < len && s[j] == '[') {
        j++;
        size_t close = j;
        while (close < len && s[close] != ']') close++;
        if (close >= len || s[close] != ']') {
          /* Malformed unclosed bracket: do NOT widen to unscoped ignore */
          return;
        }
        size_t p = j;
        while (p < close) {
          while (p < close && (s[p] == ' ' || s[p] == '\t' || s[p] == ',')) p++;
          size_t ts = p;
          while (p < close && s[p] != ',') p++;
          size_t te = p;
          while (te > ts && (s[te - 1] == ' ' || s[te - 1] == '\t')) te--;
          const char *rtok = NULL, *repl_tok = NULL;
          size_t rtok_len = 0, repl_tok_len = 0;
          bool has_col = false, has_repl = false;
          uint32_t col_val = 0;
          if (parse_ignore_token(s + ts, te - ts, &rtok, &rtok_len,
                                 &has_col, &col_val, &has_repl, &repl_tok, &repl_tok_len)) {
            bool ok = rule_token_matches(rtok, rtok_len, rule_name);
            if (ok && has_col) ok = (col > 0 && col == col_val);
            if (ok && has_repl) {
              ok = (replacement != NULL && strlen(replacement) == repl_tok_len &&
                    memcmp(replacement, repl_tok, repl_tok_len) == 0);
            }
            if (ok) {
              *matched = true;
              return;
            }
          }
        }
        i = close + 1;
        continue;
      }
      /* Unscoped `tmt:ignore` (no `[...]`) ignores all rules on this line */
      *matched = true;
      return;
    }
    i++;
  }
}

static void scan_line_for_ignore(const char *src, size_t src_len, size_t line_start, size_t line_end,
                                 const char *rule_name, uint32_t col, const char *replacement,
                                 bool *found_directive, bool *matched) {
  size_t i = line_start;
  bool in_str = false;
  while (i < line_end) {
    if (in_str) {
      if (src[i] == '\\' && i + 1 < line_end) { i += 2; continue; }
      if (src[i] == '"') in_str = false;
      i++;
      continue;
    }
    if (src[i] == '"') {
      in_str = true;
      i++;
      continue;
    }
    if (src[i] == '/' && i + 1 < line_end && src[i + 1] == '/') {
      scan_comment_for_ignore(src + i + 2, line_end - (i + 2), rule_name, col, replacement,
                              found_directive, matched);
      return;
    }
    if (src[i] == '(' && i + 1 < line_end && src[i + 1] == '*') {
      /* Scan full nested block comment across lines up to matching `* )` */
      size_t cs = i + 2;
      int depth = 1;
      size_t j = cs;
      while (j < src_len && depth > 0) {
        if (src[j] == '(' && j + 1 < src_len && src[j + 1] == '*') { depth++; j += 2; }
        else if (src[j] == '*' && j + 1 < src_len && src[j + 1] == ')') { depth--; j += 2; }
        else j++;
      }
      size_t ce = (depth == 0 && j >= 2) ? (j - 2) : src_len;
      scan_comment_for_ignore(src + cs, ce - cs, rule_name, col, replacement,
                              found_directive, matched);
      if (*matched) return;
      i = j;
      continue;
    }
    i++;
  }
}

static bool line_has_code_before_comment(const char *src, size_t ls, size_t le) {
  size_t i = ls;
  while (i < le) {
    char c = src[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { i++; continue; }
    if (c == '/' && i + 1 < le && src[i + 1] == '/') return false;
    if (c == '(' && i + 1 < le && src[i + 1] == '*') return false;
    if (c == '*' && i + 1 < le && src[i + 1] == ')') return false;
    return true;
  }
  return false;
}

bool tmt_ignore_matches_candidate(const tmt_file_index *idx, uint32_t line_no, uint32_t col,
                                  uint32_t rule_id, const char *replacement) {
  if (!idx || !idx->src || line_no == 0 || line_no > idx->line_count) return true;
  const char *rule_name = tmt_rule_name(rule_id);
  bool found = false, matched = false;

  size_t s0 = idx->line_starts[line_no - 1];
  size_t e0 = (line_no < idx->line_count) ? (size_t)idx->line_starts[line_no] : idx->len;
  scan_line_for_ignore(idx->src, idx->len, s0, e0, rule_name, col, replacement, &found, &matched);
  if (found) return matched;

  if (line_no > 1) {
    size_t s1 = idx->line_starts[line_no - 2];
    size_t e1 = idx->line_starts[line_no - 1];
    if (line_has_code_before_comment(idx->src, s1, e1)) {
      return false;
    }
    scan_line_for_ignore(idx->src, idx->len, s1, e1, rule_name, col, replacement, &found, &matched);
    if (found) return matched;
  }
  return true;
}

bool tmt_ignore_matches_rule(const tmt_file_index *idx, uint32_t line_no, uint32_t rule_id) {
  return tmt_ignore_matches_candidate(idx, line_no, 0, rule_id, NULL);
}

static size_t warn_comment_ignore_directives(const char *s, size_t len,
                                             const char *file_path, uint32_t line_no,
                                             FILE *err_out) {
  const char *needle = "tmt:ignore";
  const size_t nlen = 10;
  size_t warnings = 0;
  size_t i = 0;
  while (i + nlen <= len) {
    if (memcmp(s + i, needle, nlen) == 0) {
      size_t j = i + nlen;
      if (j < len && s[j] == '[') {
        j++;
        size_t close = j;
        while (close < len && s[close] != ']') close++;
        if (close >= len || s[close] != ']') {
          if (err_out) {
            fprintf(err_out, "warning: %s:%u: malformed tmt:ignore directive (missing closing ']') — ignored\n",
                    file_path ? file_path : "<input>", line_no);
          }
          return warnings + 1;
        }
        size_t p = j;
        size_t tok_count = 0;
        while (p < close) {
          while (p < close && (s[p] == ' ' || s[p] == '\t' || s[p] == ',')) p++;
          size_t ts = p;
          while (p < close && s[p] != ',') p++;
          size_t te = p;
          while (te > ts && (s[te - 1] == ' ' || s[te - 1] == '\t')) te--;
          if (te == ts) continue;
          tok_count++;
          const char *rtok = NULL, *repl_tok = NULL;
          size_t rtok_len = 0, repl_tok_len = 0;
          bool has_col = false, has_repl = false;
          uint32_t col_val = 0;
          if (!parse_ignore_token(s + ts, te - ts, &rtok, &rtok_len,
                                  &has_col, &col_val, &has_repl, &repl_tok, &repl_tok_len)) {
            if (err_out) {
              fprintf(err_out, "warning: %s:%u: invalid tmt:ignore[...] qualifier '%.*s'\n",
                      file_path ? file_path : "<input>", line_no, (int)(te - ts), s + ts);
            }
            warnings++;
          } else if (!is_valid_rule_token(rtok, rtok_len)) {
            char rbuf[64];
            size_t cl = rtok_len < sizeof(rbuf) - 1 ? rtok_len : sizeof(rbuf) - 1;
            memcpy(rbuf, rtok, cl);
            rbuf[cl] = '\0';
            const char *sugg = tmt_suggest_rule_name(rbuf);
            if (err_out) {
              if (sugg) {
                fprintf(err_out, "warning: %s:%u: unknown rule '%s' in tmt:ignore[...] (did you mean '%s'?)\n",
                        file_path ? file_path : "<input>", line_no, rbuf, sugg);
              } else {
                fprintf(err_out, "warning: %s:%u: unknown rule '%s' in tmt:ignore[...] — will not suppress any mutant\n",
                        file_path ? file_path : "<input>", line_no, rbuf);
              }
            }
            warnings++;
          }
        }
        if (tok_count == 0) {
          if (err_out) {
            fprintf(err_out, "warning: %s:%u: empty tmt:ignore[] directive — ignored\n",
                    file_path ? file_path : "<input>", line_no);
          }
          warnings++;
        }
        i = close + 1;
        continue;
      }
      i = j;
      continue;
    }
    i++;
  }
  return warnings;
}

size_t tmt_warn_invalid_ignore_directives(const tmt_file_index *idx, const char *file_path, FILE *err_out) {
  if (!idx || !idx->src || idx->line_count == 0) return 0;
  size_t total = 0;
  for (size_t li = 0; li < idx->line_count; li++) {
    size_t ls = idx->line_starts[li];
    size_t le = (li + 1 < idx->line_count) ? (size_t)idx->line_starts[li + 1] : idx->len;
    size_t i = ls;
    bool in_str = false;
    while (i < le) {
      if (in_str) {
        if (idx->src[i] == '\\' && i + 1 < le) { i += 2; continue; }
        if (idx->src[i] == '"') in_str = false;
        i++;
        continue;
      }
      if (idx->src[i] == '"') { in_str = true; i++; continue; }
      if (idx->src[i] == '/' && i + 1 < le && idx->src[i + 1] == '/') {
        total += warn_comment_ignore_directives(idx->src + i + 2, le - (i + 2),
                                                file_path, (uint32_t)(li + 1), err_out);
        break;
      }
      if (idx->src[i] == '(' && i + 1 < le && idx->src[i + 1] == '*') {
        size_t cs = i + 2;
        int depth = 1;
        size_t j = cs;
        while (j < idx->len && depth > 0) {
          if (idx->src[j] == '(' && j + 1 < idx->len && idx->src[j + 1] == '*') { depth++; j += 2; }
          else if (idx->src[j] == '*' && j + 1 < idx->len && idx->src[j + 1] == ')') { depth--; j += 2; }
          else j++;
        }
        size_t ce = (depth == 0 && j >= 2) ? (j - 2) : idx->len;
        total += warn_comment_ignore_directives(idx->src + cs, ce - cs,
                                                file_path, (uint32_t)(li + 1), err_out);
        i = j;
        continue;
      }
      i++;
    }
  }
  return total;
}

static bool comment_has_valid_ignore_directive(const char *s, size_t len) {
  const char *needle = "tmt:ignore";
  const size_t nlen = 10;
  size_t i = 0;
  while (i + nlen <= len) {
    if (memcmp(s + i, needle, nlen) == 0) {
      size_t j = i + nlen;
      if (j < len && s[j] == '[') {
        j++;
        size_t close = j;
        while (close < len && s[close] != ']') close++;
        if (close >= len || s[close] != ']') return false;
        size_t p = j;
        while (p < close) {
          while (p < close && (s[p] == ' ' || s[p] == '\t' || s[p] == ',')) p++;
          size_t ts = p;
          while (p < close && s[p] != ',') p++;
          size_t te = p;
          while (te > ts && (s[te - 1] == ' ' || s[te - 1] == '\t')) te--;
          if (te == ts) continue;
          const char *rtok = NULL, *repl_tok = NULL;
          size_t rtok_len = 0, repl_tok_len = 0;
          bool has_col = false, has_repl = false;
          uint32_t col_val = 0;
          if (parse_ignore_token(s + ts, te - ts, &rtok, &rtok_len,
                                 &has_col, &col_val, &has_repl, &repl_tok, &repl_tok_len) &&
              is_valid_rule_token(rtok, rtok_len)) {
            return true;
          }
        }
        i = close + 1;
        continue;
      }
      return true;
    }
    i++;
  }
  return false;
}

size_t tmt_warn_unused_ignore_directives(const tmt_file_index *idx,
                                         const char *file_path,
                                         const TmtPulseTypes_candidate *cands,
                                         uint32_t cand_count,
                                         const char *src_bytes, size_t src_len,
                                         FILE *err_out) {
  if (!idx || !idx->src || idx->line_count == 0) return 0;
  size_t warnings = 0;
  for (size_t li = 0; li < idx->line_count; li++) {
    size_t ls = idx->line_starts[li];
    size_t le = (li + 1 < idx->line_count) ? (size_t)idx->line_starts[li + 1] : idx->len;
    size_t i = ls;
    bool in_str = false;
    bool has_code_before_comment = false;
    bool has_valid_dir = false;
    uint32_t line_no = (uint32_t)(li + 1);
    uint32_t end_line_no = line_no;
    while (i < le) {
      if (in_str) {
        if (idx->src[i] == '\\' && i + 1 < le) { i += 2; continue; }
        if (idx->src[i] == '"') in_str = false;
        i++;
        continue;
      }
      if (idx->src[i] == '"') { has_code_before_comment = true; in_str = true; i++; continue; }
      if (idx->src[i] == '/' && i + 1 < le && idx->src[i + 1] == '/') {
        if (comment_has_valid_ignore_directive(idx->src + i + 2, le - (i + 2))) {
          has_valid_dir = true;
        }
        break;
      }
      if (idx->src[i] == '(' && i + 1 < le && idx->src[i + 1] == '*') {
        size_t cs = i + 2;
        int depth = 1;
        size_t j = cs;
        uint32_t extra_lines = 0;
        while (j < idx->len && depth > 0) {
          if (idx->src[j] == '\n') extra_lines++;
          if (idx->src[j] == '(' && j + 1 < idx->len && idx->src[j + 1] == '*') { depth++; j += 2; }
          else if (idx->src[j] == '*' && j + 1 < idx->len && idx->src[j + 1] == ')') { depth--; j += 2; }
          else j++;
        }
        size_t ce = (depth == 0 && j >= 2) ? (j - 2) : idx->len;
        if (comment_has_valid_ignore_directive(idx->src + cs, ce - cs)) {
          has_valid_dir = true;
          if (line_no + extra_lines > end_line_no) end_line_no = line_no + extra_lines;
        }
        i = j;
        continue;
      }
      if (idx->src[i] != ' ' && idx->src[i] != '\t' && idx->src[i] != '\r' && idx->src[i] != '\n') {
        has_code_before_comment = true;
      }
      i++;
    }
    if (!has_valid_dir) continue;

    uint32_t max_target_line = has_code_before_comment ? line_no : (end_line_no + 1);
    bool any_matched = false;
    for (uint32_t ci = 0; ci < cand_count; ci++) {
      const TmtPulseTypes_candidate *c = &cands[ci];
      if (c->edit.line < line_no || c->edit.line > max_target_line) continue;
      char orig[64], repl[64];
      if (!tmt_compute_replacement(c, src_bytes, src_len, orig, sizeof(orig), repl, sizeof(repl))) {
        continue;
      }
      if (c->edit.line > line_no && c->edit.line <= idx->line_count) {
        /* If the candidate's own line has a tmt:ignore directive, it takes precedence over this preceding line */
        size_t cs0 = idx->line_starts[c->edit.line - 1];
        size_t ce0 = (c->edit.line < idx->line_count) ? (size_t)idx->line_starts[c->edit.line] : idx->len;
        bool found_same = false, matched_same = false;
        scan_line_for_ignore(idx->src, idx->len, cs0, ce0,
                             tmt_rule_name(c->rule_id), c->edit.col, repl,
                             &found_same, &matched_same);
        if (found_same) continue;
      }
      bool found = false, matched = false;
      scan_line_for_ignore(idx->src, idx->len, ls, le,
                           tmt_rule_name(c->rule_id), c->edit.col, repl,
                           &found, &matched);
      if (matched) {
        any_matched = true;
        break;
      }
    }
    if (!any_matched) {
      if (err_out) {
        /* Collect available candidate selectors on target line(s) for actionable feedback */
        char avail[512] = "";
        size_t avail_len = 0;
        size_t avail_count = 0;
        uint32_t avail_line = 0;
        for (uint32_t ci = 0; ci < cand_count; ci++) {
          const TmtPulseTypes_candidate *c = &cands[ci];
          if (c->edit.line < line_no || c->edit.line > max_target_line) continue;
          char orig[64], repl[64];
          if (!tmt_compute_replacement(c, src_bytes, src_len, orig, sizeof(orig), repl, sizeof(repl))) {
            continue;
          }
          if (c->edit.line > line_no && c->edit.line <= idx->line_count) {
            /* Same precedence rule: if the candidate's own line has a tmt:ignore directive,
               this preceding-line directive cannot target it */
            size_t cs0 = idx->line_starts[c->edit.line - 1];
            size_t ce0 = (c->edit.line < idx->line_count) ? (size_t)idx->line_starts[c->edit.line] : idx->len;
            bool found_same = false, matched_same = false;
            scan_line_for_ignore(idx->src, idx->len, cs0, ce0,
                                 tmt_rule_name(c->rule_id), c->edit.col, repl,
                                 &found_same, &matched_same);
            if (found_same) continue;
          }
          if (avail_line == 0) avail_line = c->edit.line;
          avail_count++;
          if (avail_count <= 6) {
            char short_rule[64];
            tmt_short_rule_name(tmt_rule_name(c->rule_id), short_rule, sizeof(short_rule));
            int n = snprintf(avail + avail_len, sizeof(avail) - avail_len, "%s%s@%u:%s",
                             avail_count > 1 ? ", " : "",
                             short_rule, c->edit.col, repl);
            if (n > 0 && (size_t)n < sizeof(avail) - avail_len) {
              avail_len += (size_t)n;
            }
          }
        }
        if (avail_count > 0) {
          fprintf(err_out,
                  "warning: %s:%u: unused tmt:ignore directive (matched 0 mutation candidates; available on line %u: %s%s)\n",
                  file_path ? file_path : "<input>", line_no, avail_line, avail,
                  avail_count > 6 ? ", ..." : "");
        } else {
          fprintf(err_out, "warning: %s:%u: unused tmt:ignore directive (matched 0 mutation candidates)\n",
                  file_path ? file_path : "<input>", line_no);
        }
      }
      warnings++;
    }
  }
  return warnings;
}

void tmt_extract_source_line(const char *src, size_t len, uint32_t line_no, char *out, size_t cap) {
  out[0] = '\0';
  if (line_no == 0 || cap == 0) return;
  uint32_t cur = 1;
  size_t i = 0;
  while (i < len && cur < line_no) {
    if (src[i] == '\n') cur++;
    i++;
  }
  if (cur != line_no) return;
  while (i < len && (src[i] == ' ' || src[i] == '\t')) i++;
  size_t j = i;
  while (j < len && src[j] != '\n' && src[j] != '\r') j++;
  size_t n = j - i;
  if (n >= cap) n = cap - 1;
  memcpy(out, src + i, n);
  out[n] = '\0';
}

void tmt_normalize_source_context(const char *src, char *out, size_t out_cap) {
  if (!out || out_cap == 0) return;
  out[0] = '\0';
  if (!src) return;

  size_t w = 0;
  bool in_str = false;
  bool pending_ws = false;
  size_t i = 0;

  while (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n') i++;

  while (src[i] != '\0' && w + 1 < out_cap) {
    char c = src[i];
    if (in_str) {
      out[w++] = c;
      i++;
      if (c == '\\' && src[i] != '\0' && w + 1 < out_cap) {
        out[w++] = src[i++];
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }

    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (w > 0) pending_ws = true;
      i++;
      continue;
    }

    if (pending_ws) {
      out[w++] = ' ';
      pending_ws = false;
      if (w + 1 >= out_cap) break;
    }

    if (c == '"') {
      in_str = true;
      out[w++] = c;
      i++;
      continue;
    }

    /* Preserve F* char literals ('x' or '\x') verbatim without mistaking type vars ('a) */
    if (c == '\'') {
      size_t clen = 0;
      if (src[i + 1] == '\\' && src[i + 2] != '\0' && src[i + 3] == '\'') {
        clen = 4;
      } else if (src[i + 1] != '\0' && src[i + 1] != '\'' && src[i + 2] == '\'') {
        clen = 3;
      }
      if (clen > 0) {
        for (size_t k = 0; k < clen && w + 1 < out_cap; k++) {
          out[w++] = src[i + k];
        }
        i += clen;
        continue;
      }
    }

    out[w++] = c;
    i++;
  }
  out[w] = '\0';
  tmt_utf8_truncate_inplace(out, out_cap - 1);
}

void tmt_hash_source_line_normalized(const tmt_file_index *idx, uint32_t line_no,
                                     char *out, size_t out_cap) {
  if (!out || out_cap == 0) return;
  out[0] = '\0';
  if (!idx || !idx->src || line_no == 0 || line_no > idx->line_count) return;
  size_t line_start = idx->line_starts[line_no - 1];
  size_t end = (line_no < idx->line_count) ? idx->line_starts[line_no] : idx->len;
  while (end > line_start && (idx->src[end - 1] == '\n' || idx->src[end - 1] == '\r')) end--;

  /* Determine whether line_start begins inside a multi-line string literal */
  bool in_str = false;
  int block_depth = 0;
  bool in_line_comment = false;
  for (size_t p = 0; p < line_start; p++) {
    char c = idx->src[p];
    if (in_line_comment) {
      if (c == '\n') in_line_comment = false;
      continue;
    }
    if (in_str) {
      if (c == '\\' && p + 1 < line_start) { p++; continue; }
      if (c == '"') in_str = false;
      continue;
    }
    if (block_depth > 0) {
      if (c == '(' && p + 1 < line_start && idx->src[p + 1] == '*') { block_depth++; p++; }
      else if (c == '*' && p + 1 < line_start && idx->src[p + 1] == ')') { block_depth--; p++; }
      continue;
    }
    if (c == '/' && p + 1 < line_start && idx->src[p + 1] == '/') {
      in_line_comment = true;
      p++;
    } else if (c == '(' && p + 1 < line_start && idx->src[p + 1] == '*') {
      block_depth = 1;
      p++;
    } else if (c == '"') {
      in_str = true;
    }
  }

  size_t i = line_start;
  if (!in_str) {
    while (i < end && (idx->src[i] == ' ' || idx->src[i] == '\t')) i++;
  }

  uint64_t h = tmt_fnv1a64_init();
  bool pending_ws = false;
  bool emitted_any = false;
  while (i < end) {
    char c = idx->src[i];
    if (in_str) {
      h = tmt_fnv1a64_update(h, &c, 1);
      emitted_any = true;
      i++;
      if (c == '\\' && i < end) {
        char esc = idx->src[i++];
        h = tmt_fnv1a64_update(h, &esc, 1);
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (emitted_any) pending_ws = true;
      i++;
      continue;
    }
    if (pending_ws) {
      char sp = ' ';
      h = tmt_fnv1a64_update(h, &sp, 1);
      pending_ws = false;
    }
    if (c == '"') {
      in_str = true;
      h = tmt_fnv1a64_update(h, &c, 1);
      emitted_any = true;
      i++;
      continue;
    }
    if (c == '\'') {
      size_t clen = 0;
      if (i + 3 < end && idx->src[i + 1] == '\\' && idx->src[i + 3] == '\'') {
        clen = 4;
      } else if (i + 2 < end && idx->src[i + 1] != '\'' && idx->src[i + 2] == '\'') {
        clen = 3;
      }
      if (clen > 0) {
        h = tmt_fnv1a64_update(h, idx->src + i, clen);
        emitted_any = true;
        i += clen;
        continue;
      }
    }
    h = tmt_fnv1a64_update(h, &c, 1);
    emitted_any = true;
    i++;
  }
  if (!emitted_any) return;
  snprintf(out, out_cap, "%016llx", (unsigned long long)h);
}

const char *tmt_verdict_name(uint8_t verdict) {
  switch (verdict) {
    case 1: return "proof_killed";
    case 2: return "spec_gap";
    case 3: return "input_gap";
    case 4: return "assertion_gap";
    case 5: return "survived";
    case 6: return "unreached";
    case 7: return "timeout";
    case 8: return "ignored";
    default: return "unknown";
  }
}

static bool replace_decimal_literal(const TmtPulseTypes_candidate *c, const char *original,
                                    char *replacement, size_t cap) {
  if (cap < 2) return false;
  size_t len = 0;
  for (const char *p = original; *p; p++) {
    if (*p == '_' || (len == 0 && *p == '0')) continue;
    if (len == cap - 1) return false;
    replacement[len++] = *p;
  }
  if (len == 0) replacement[len++] = '0';
  replacement[len] = '\0';

  bool zero = len == 1 && replacement[0] == '0';
  if (c->rule_id == 16) {
    if (len == 1 && replacement[0] <= '1') return false;
    memcpy(replacement, "0", 2);
    return true;
  }
  if (c->repl_kind == 19) {
    if (zero) return false;
    size_t i = len;
    while (replacement[i - 1] == '0') replacement[--i] = '9';
    replacement[i - 1]--;
    if (len > 1 && replacement[0] == '0') memmove(replacement, replacement + 1, len);
    return true;
  }
  if (c->repl_kind != 20) return false;
  size_t i = len;
  while (i > 0 && replacement[i - 1] == '9') replacement[--i] = '0';
  if (i > 0) {
    replacement[i - 1]++;
  } else {
    if (len >= cap - 1) return false;
    memmove(replacement + 1, replacement, len + 1);
    replacement[0] = '1';
  }
  return true;
}

bool tmt_compute_replacement(const TmtPulseTypes_candidate *c,
                             const char *src, size_t src_len,
                             char *orig_out, size_t orig_cap,
                             char *repl_out, size_t repl_cap) {
  if (!c || !src || c->edit.first >= c->edit.last || c->edit.last > src_len) return false;
  size_t olen = (size_t)(c->edit.last - c->edit.first);
  if (olen >= orig_cap) olen = orig_cap - 1;
  memcpy(orig_out, src + c->edit.first, olen);
  orig_out[olen] = '\0';

  if (c->rule_id == 1 || c->rule_id == 6 || c->rule_id == 8 || c->rule_id == 14 ||
      (c->rule_id == 13 && isalpha((unsigned char)orig_out[0]))) {
    const char *rep = NULL;
    switch (c->repl_kind) {
      case 1: rep = "lt"; break;
      case 2: rep = "lte"; break;
      case 3: rep = "gt"; break;
      case 4: rep = "gte"; break;
      case 11: rep = "add"; break;
      case 12: rep = "sub"; break;
      case 13: rep = "mul"; break;
      case 14: rep = "div"; break;
      case 15: rep = "logand"; break;
      case 16: rep = "logor"; break;
      case 17: rep = "shift_left"; break;
      case 18: rep = "shift_right"; break;
      case 21: rep = "rem"; break;
      case 22: rep = "logxor"; break;
      default: return false;
    }
    snprintf(repl_out, repl_cap, "%s", rep);
    return true;
  }

  if (c->rule_id == 2 || c->rule_id == 3 || c->rule_id == 13) {
    bool has_caret = (olen > 0 && orig_out[olen - 1] == '^');
    const char *base = NULL;
    switch (c->repl_kind) {
      case 1: base = "<"; break;
      case 2: base = "<="; break;
      case 3: base = ">"; break;
      case 4: base = ">="; break;
      case 5: base = "="; break;
      case 6: base = "<>"; break;
      default: return false;
    }
    snprintf(repl_out, repl_cap, "%s%s", base, has_caret ? "^" : "");
    return true;
  }

  if (c->rule_id == 4) {
    snprintf(repl_out, repl_cap, "%s", c->repl_kind == 7 ? "&&" : "||");
    return true;
  }

  if (c->rule_id == 5) {
    snprintf(repl_out, repl_cap, "%s", c->repl_kind == 9 ? "true" : "false");
    return true;
  }

  if (c->rule_id == 9) {
    snprintf(repl_out, repl_cap, "id");
    return true;
  }

  if (c->rule_id == 10) {
    snprintf(repl_out, repl_cap, "(fun _ -> None)");
    return true;
  }

  if (c->rule_id == 11) {
    snprintf(repl_out, repl_cap, "%s", c->repl_kind == 27 ? "min" : "max");
    return true;
  }

  if (c->rule_id == 12) {
    const char *rep = NULL;
    switch (c->repl_kind) {
      case 29: rep = "hd"; break;
      case 30: rep = "last"; break;
      case 31: rep = "head"; break;
      case 32: rep = "tail"; break;
      case 33: rep = "init"; break;
      default: return false;
    }
    snprintf(repl_out, repl_cap, "%s", rep);
    return true;
  }

  if (c->rule_id == 15) {
    const char *rep = NULL;
    switch (c->repl_kind) {
      case 11: rep = "+"; break;
      case 12: rep = "-"; break;
      case 13: rep = "*"; break;
      case 14: rep = "/"; break;
      default: return false;
    }
    snprintf(repl_out, repl_cap, "%s", rep);
    return true;
  }

  if (c->rule_id == 17) {
    snprintf(repl_out, repl_cap, "if not");
    return true;
  }

  if (c->rule_id == 18) {
    /* Look past whitespace and line comments, but leave trailing trivia and
       the next connective outside the edit. Reject unfamiliar syntax. */
    const char *op = src + c->edit.first, *end = src + src_len;
    const char *p = src + c->edit.last, *rhs = NULL, *stop = p;
    size_t depth = 0, parts = 0;
    if (olen != 2 || (op > src && op[-1] == *op)) return false;
    for (;;) {
      pal_token t = pal_next_token(&p, end);
      if (!t.len) break;
      char ch = *t.start;
      if (ch == '/' && p < end && *p == '/') {
        while (p < end && *p != '\n') ++p;
        continue;
      }
      if (!depth) {
        if (ch == ')' || ch == ']' || ch == '}' || ch == ';' || ch == ',' ||
            (ch == '-' && p < end && *p == '>') ||
            (ch == '=' && end - p >= 2 && !memcmp(p, "=>", 2)) ||
            (ch == '<' && end - p >= 3 && !memcmp(p, "==>", 3)) ||
            ((ch == '&' || ch == '|') && p < end && *p == ch &&
             (end - p == 1 || p[1] != ch)) ||
            PAL_TOKEN_IS(t, "then") || PAL_TOKEN_IS(t, "else") || PAL_TOKEN_IS(t, "in") ||
            PAL_TOKEN_IS(t, "open") || PAL_TOKEN_IS(t, "module") || PAL_TOKEN_IS(t, "type") ||
            PAL_TOKEN_IS(t, "val") || PAL_TOKEN_IS(t, "include") || PAL_TOKEN_IS(t, "exception") ||
            PAL_TOKEN_IS(t, "and") || PAL_TOKEN_IS(t, "private") || PAL_TOKEN_IS(t, "noextract") ||
            PAL_TOKEN_IS(t, "inline_for_extraction") || PAL_TOKEN_IS(t, "unfold") ||
            PAL_TOKEN_IS(t, "assume") || PAL_TOKEN_IS(t, "fn") ||
            (PAL_TOKEN_IS(t, "let") && rhs && memchr(stop, '\n', (size_t)(t.start - stop)))) break;
        if (rhs && t.start[-1] == '\n') return false;
        if (PAL_TOKEN_IS(t, "if") || PAL_TOKEN_IS(t, "let") || PAL_TOKEN_IS(t, "match") ||
            PAL_TOKEN_IS(t, "fun") || PAL_TOKEN_IS(t, "with") || PAL_TOKEN_IS(t, "function"))
          return false;
        ++parts;
      }
      if (ch == '(') {
        if (p < end && *p == '*') return false;
        ++depth;
      } else if (ch == ')') {
        --depth;
      } else if (!isalnum((unsigned char)ch) && ch != '_' && !strchr("=<>+-*/%^", ch) &&
                 !(depth && strchr("&|,", ch))) {
        return false;
      }
      if (!rhs) rhs = t.start;
      stop = p;
    }
    if (!rhs || depth || src_len > UINT32_MAX) return false;
    uint32_t length = TmtPulseTypes_boolean_edit_length(
      (uint32_t)(stop - op), (uint32_t)(stop - rhs), parts == 1, rhs > op + 2);
    if (!length || length >= orig_cap) return false;
    memcpy(orig_out, op, length);
    orig_out[length] = '\0';
    int written = length == 2
      ? snprintf(repl_out, repl_cap, "%.*s not", 2, op)
      : snprintf(repl_out, repl_cap, "%.*s not (%.*s)", 2, op, (int)(stop - rhs), rhs);
    return written >= 0 && (size_t)written < repl_cap;
  }
#undef PAL_TOKEN_IS

  if (c->rule_id == 7 || c->rule_id == 16) {
    if (olen != c->edit.last - c->edit.first) return false;
    if (strspn(orig_out, "0123456789_") == olen) {
      return replace_decimal_literal(c, orig_out, repl_out, repl_cap);
    }
    /* Parse decimal prefix and suffix (e.g. "226uy" -> 226, "uy") */
    size_t i = 0;
    uint64_t val = 0;
    while (i < olen && (isdigit((unsigned char)orig_out[i]) || orig_out[i] == '_')) {
      if (orig_out[i] != '_') {
        if (val > 1000000000000ULL) return false;
        val = val * 10 + (uint64_t)(orig_out[i] - '0');
      }
      i++;
    }
    const char *suffix = orig_out + i;
    if (c->rule_id == 16) {
      /* Replace non-trivial literal (> 1) with 0<suffix> (avoid duplicating 1->0 from threshold dec) */
      if (val <= 1) return false;
      snprintf(repl_out, repl_cap, "0%s", suffix);
      return true;
    }
    if (c->repl_kind == 19) {
      if (val == 0) return false;
      snprintf(repl_out, repl_cap, "%llu%s", (unsigned long long)(val - 1), suffix);
      return true;
    } else if (c->repl_kind == 20) {
      /* Guard against overflowing machine integer type upper bounds */
      if (strcmp(suffix, "uy") == 0 && val >= 255ULL) return false;
      if (strcmp(suffix, "us") == 0 && val >= 65535ULL) return false;
      if (strcmp(suffix, "ul") == 0 && val >= 4294967295ULL) return false;
      if (strcmp(suffix, "y") == 0 && val >= 127ULL) return false;
      if (strcmp(suffix, "s") == 0 && val >= 32767ULL) return false;
      if (strcmp(suffix, "l") == 0 && val >= 2147483647ULL) return false;
      snprintf(repl_out, repl_cap, "%llu%s", (unsigned long long)(val + 1), suffix);
      return true;
    }
    return false;
  }

  return false;
}

void tmt_make_finding_id(const char *file, const TmtPulseTypes_candidate *c,
                         const char *orig_text, const char *repl_text,
                         char *out, size_t out_cap) {
  uint64_t h = tmt_fnv1a64_init();
  const char sep = ':';
  char num[64];
  int nl = snprintf(num, sizeof(num), "%u:%u", c->edit.line, c->edit.col);
  if (nl < 0) nl = 0;
  if ((size_t)nl >= sizeof(num)) nl = (int)(sizeof(num) - 1);

  h = tmt_fnv1a64_update(h, file, strlen(file));
  h = tmt_fnv1a64_update(h, &sep, 1);
  h = tmt_fnv1a64_update(h, num, (size_t)nl);
  h = tmt_fnv1a64_update(h, &sep, 1);
  const char *rname = tmt_rule_name(c->rule_id);
  h = tmt_fnv1a64_update(h, rname, strlen(rname));
  h = tmt_fnv1a64_update(h, &sep, 1);
  h = tmt_fnv1a64_update(h, orig_text, strlen(orig_text));
  h = tmt_fnv1a64_update(h, "->", 2);
  h = tmt_fnv1a64_update(h, repl_text, strlen(repl_text));
  snprintf(out, out_cap, "tmt-%016llx", (unsigned long long)h);
}

#ifndef _WIN32
volatile sig_atomic_t g_tmt_interrupted = 0;
_Atomic int *g_tmt_command_group = NULL;

/* A worker can die between fork and publication. Never exec an untracked
   command. Only the worker writes this slot, so a late child cannot clobber
   the next trial's group after the slot has been reused. */
static pid_t fork_command(void) {
  pid_t supervisor = getpid();
  pid_t pid = fork();
  if (pid > 0) {
    setpgid(pid, pid);
    if (g_tmt_command_group) atomic_store(g_tmt_command_group, pid);
  } else if (pid == 0) {
    /* Either side may win the setpgid race. Check the actual group. */
    if (getpgrp() != getpid() && setpgid(0, 0) != 0 && getpgrp() != getpid()) _exit(127);
    if (g_tmt_command_group) {
      while (atomic_load(g_tmt_command_group) != getpid()) {
        if (getppid() != supervisor) _exit(127);
        struct timespec ts = {0, 100000};
        nanosleep(&ts, NULL);
      }
      if (getppid() != supervisor) _exit(127);
    }
  }
  return pid;
}

static void drain_fd_nonblock(int fd, char *err_buf, size_t err_cap, size_t *err_used) {
  if (fd < 0) return;
  char discard[256];
  size_t budget = 8192;
  while (budget > 0) {
    if (err_buf && err_used && *err_used + 1 < err_cap) {
      size_t want = err_cap - 1 - *err_used;
      if (want > budget) want = budget;
      ssize_t r = read(fd, err_buf + *err_used, want);
      if (r > 0) { *err_used += (size_t)r; err_buf[*err_used] = '\0'; budget -= (size_t)r; continue; }
    } else {
      size_t want = sizeof(discard) < budget ? sizeof(discard) : budget;
      ssize_t r = read(fd, discard, want);
      if (r > 0) { budget -= (size_t)r; continue; }
    }
    break;
  }
}

static bool terminate_pgroup_graceful(pid_t pid, uint32_t grace_sec, bool for_interrupt,
                                      int *status,
                                      int err_fd, char *err_buf, size_t err_cap, size_t *err_used) {
  kill(-pid, SIGTERM);
  double grace_deadline = tmt_now_ms() + (double)grace_sec * 1000.0;
  bool shortened_for_interrupt = for_interrupt;
  bool leader_reaped = false;
  for (;;) {
    drain_fd_nonblock(err_fd, err_buf, err_cap, err_used);
    if (!leader_reaped) {
      pid_t w = waitpid(pid, status, WNOHANG);
      if (w == pid || (w < 0 && errno != EINTR)) {
        leader_reaped = true;
      }
    }
    if (leader_reaped) {
      /* Also ensure no descendants remain in process group -pid */
      if (kill(-pid, 0) != 0 && errno == ESRCH) return false;
    }
    if (!shortened_for_interrupt && g_tmt_interrupted != 0) {
      shortened_for_interrupt = true;
      uint32_t int_grace = grace_sec < 2 ? grace_sec : 2;
      double int_deadline = tmt_now_ms() + (double)int_grace * 1000.0;
      if (int_deadline < grace_deadline) grace_deadline = int_deadline;
    }
    if (tmt_now_ms() >= grace_deadline) break;
    struct timespec ts = {0, 10000000};
    nanosleep(&ts, NULL);
  }
  kill(-pid, SIGKILL);
  if (!leader_reaped) {
    while (waitpid(pid, status, 0) < 0 && errno == EINTR) {}
  }
  drain_fd_nonblock(err_fd, err_buf, err_cap, err_used);
  return true;
}
#endif

typedef struct {
  char tail[512];
  size_t used;
  bool solver, fatal, failed;
  char current[512], excerpt[512];
  size_t length;
  bool have_error;
} solver_diagnostics;

/* Scan both streams independently of the short human-readable excerpt.
   Keep enough overlap for markers crossing a read or buffer boundary. */
static void scan_solver_diagnostics(solver_diagnostics *d, const char *bytes, size_t len) {
  for (size_t i = 0; i < len && !d->failed; i++) {
    unsigned char ch = (unsigned char)bytes[i];
    bool end = ch == '\n' || ch == '\r';
    /* Keep the original case and the start of each line, even when the
       solver scan below slides its window or a pipe read splits the line. */
    if (end && d->length) {
      d->current[d->length] = 0;
      bool startup = strstr(d->current, "Creating new z3proc") != NULL;
      bool is_error = !strncmp(d->current, "* Error", 7) ||
                      (!strncmp(d->current, "::error ", 8) && strstr(d->current, "* Error") != NULL);
      if (TmtPulseTypes_prefer_diagnostic(d->excerpt[0] != 0, d->have_error, startup, is_error)) {
        memcpy(d->excerpt, d->current, d->length + 1);
        d->have_error = is_error;
      }
      d->length = 0;
    } else if (!end && !d->have_error && d->length < sizeof(d->current) - 1 &&
               (d->length || !isspace(ch))) {
      d->current[d->length++] = (char)ch;
    }
    if (!end) d->tail[d->used++] = (char)tolower(ch);
    if (!end && d->used < sizeof(d->tail) - 1 && i + 1 < len) continue;
    d->tail[d->used] = 0;
    const char *line = d->tail;
    /* A startup failure can precede the first query. F* prints "Killed"
       on a separate line following "Unexpected output from Z3:". */
    d->solver |= strstr(line, "z3") || strstr(line, "smt solver") || strstr(line, "reason-unknown=");
    d->fatal |= strstr(line, "killed") || strstr(line, "sigkill") || strstr(line, "out of memory") ||
                strstr(line, "out-of-memory") || strstr(line, " oom") || strstr(line, "signal 9") ||
                strstr(line, "could not run z3") || strstr(line, "could not start smt solver") ||
                strstr(line, "exit code 137");
    bool pipe_error = strstr(line, "unexpected error: sys_error(\"broken pipe\")") ||
                      strstr(line, "unexpected error: unix.unix_error(unix.epipe,");
    bool query_killed = strstr(line, "reason-unknown=killed") || strstr(line, "killed (rlimit=");
    d->failed = pipe_error || TmtPulseTypes_solver_failure(query_killed, d->solver, d->fatal);
    if (end) {
      d->used = 0;
      d->solver = strstr(line, "unexpected output from z3:") != NULL;
      d->fatal = false;
    } else if (d->used > 64) {
      memmove(d->tail, d->tail + d->used - 64, 64);
      d->used = 64;
    }
  }
}

static int run_cmd_with_env(char *const argv[], const char *cwd, char *env_block,
                           uint32_t timeout_sec, uint32_t kill_grace_sec,
                           bool *timed_out, bool *grace_escalated,
                           char *err_buf, size_t err_cap) {
  bool verifier = argv[1] && !strcmp(argv[1], "--query_stats");
  solver_diagnostics diagnostics = {0};
  if (timed_out) *timed_out = false;
  if (grace_escalated) *grace_escalated = false;
  if (err_buf && err_cap > 0) err_buf[0] = '\0';

#ifdef _WIN32
  (void)kill_grace_sec;
  /* Build quoted command line for CreateProcessA */
  char cmdline[32767];
  size_t pos = 0;
  for (int i = 0; argv[i]; i++) {
    if (pos + 4 >= sizeof(cmdline) || strlen(argv[i]) > (sizeof(cmdline) - pos - 4) / 2) {
      if (err_buf && err_cap) snprintf(err_buf, err_cap, "Windows command line too long");
      return -1;
    }
    if (i > 0) cmdline[pos++] = ' ';
    bool need_q = (strchr(argv[i], ' ') != NULL || strchr(argv[i], '\t') != NULL || argv[i][0] == '\0');
    if (need_q) cmdline[pos++] = '"';
    for (const char *p = argv[i]; *p; p++) {
      if (*p == '"') cmdline[pos++] = '\\';
      cmdline[pos++] = *p;
    }
    if (need_q) cmdline[pos++] = '"';
  }
  cmdline[pos] = '\0';

  SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
  HANDLE err_r = NULL, err_w = NULL;
  if (!CreatePipe(&err_r, &err_w, &sa, 0)) return -1;
  SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

  STARTUPINFOA si;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul;
  si.hStdOutput = verifier ? err_w : nul;
  si.hStdError = err_w;

  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof(pi));
  HANDLE job = CreateJobObjectA(NULL, NULL);
  if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                      env_block, (cwd && cwd[0]) ? cwd : NULL, &si, &pi)) {
    CloseHandle(err_r); CloseHandle(err_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (job) CloseHandle(job);
    return -1;
  }
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(err_w);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);

  double deadline = tmt_now_ms() + (double)timeout_sec * 1000.0;
  size_t err_used = 0;
  char discard[4096];
  bool exited = false;
  for (;;) {
    DWORD avail = 0;
    size_t win_budget = 8192;
    while (win_budget > 0 && PeekNamedPipe(err_r, NULL, 0, NULL, &avail, NULL) && avail > 0) {
      DWORD got = 0;
      if (!verifier && err_buf && err_used + 1 < err_cap) {
        size_t want = err_cap - 1 - err_used;
        if (want > win_budget) want = win_budget;
        if (ReadFile(err_r, err_buf + err_used, (DWORD)want, &got, NULL) && got > 0) {
          err_used += got;
          err_buf[err_used] = '\0';
          win_budget -= got;
        } else break;
      } else {
        size_t want = sizeof(discard) < win_budget ? sizeof(discard) : win_budget;
        if (!ReadFile(err_r, discard, (DWORD)want, &got, NULL) || got == 0) break;
        if (verifier) scan_solver_diagnostics(&diagnostics, discard, got);
        win_budget -= got;
      }
    }
    if (exited) {
      if (win_budget > 0) break;
      continue;
    }
    if (WaitForSingleObject(pi.hProcess, 5) == WAIT_OBJECT_0) { exited = true; continue; }
    if (timeout_sec > 0 && tmt_now_ms() >= deadline) {
      if (timed_out) *timed_out = true;
      if (job) TerminateJobObject(job, 124);
      TerminateProcess(pi.hProcess, 124);
      WaitForSingleObject(pi.hProcess, 5000);
      break;
    }
  }
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(err_r);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  if (timed_out && *timed_out) return 124;
  int rc = (int)exit_code;
#else
  (void)env_block;
  int err_pipe[2] = {-1, -1};
  if (err_buf && err_cap > 0) {
    if (pipe(err_pipe) != 0) return -1;
  }

  pid_t pid = fork_command();
  if (pid < 0) {
    if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
    return -1;
  }
  if (pid == 0) {
    if (g_tmt_interrupted) _exit(127);
    if (cwd && cwd[0]) {
      if (chdir(cwd) != 0) _exit(127);
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(verifier && err_pipe[1] >= 0 ? err_pipe[1] : devnull, STDOUT_FILENO);
      if (err_pipe[1] >= 0) dup2(err_pipe[1], STDERR_FILENO);
      else dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    if (err_pipe[0] >= 0) close(err_pipe[0]);
    if (err_pipe[1] >= 0) close(err_pipe[1]);
    execvp(argv[0], argv);
    _exit(127);
  }

  if (err_pipe[1] >= 0) close(err_pipe[1]);
  if (err_pipe[0] >= 0) {
    int flags = fcntl(err_pipe[0], F_GETFL, 0);
    fcntl(err_pipe[0], F_SETFL, flags | O_NONBLOCK);
  }

  double deadline = tmt_now_ms() + (double)timeout_sec * 1000.0;
  int status = 0;
  size_t err_used = 0;
  char chunk[4096];
  bool exited = false;
  for (;;) {
    int reads = 0;
    if (err_pipe[0] >= 0) {
      for (; reads < 16; reads++) {
        ssize_t n = read(err_pipe[0], chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (verifier) {
          scan_solver_diagnostics(&diagnostics, chunk, (size_t)n);
          continue;
        }
        size_t copy = err_cap - 1 - err_used;
        if (copy > (size_t)n) copy = (size_t)n;
        memcpy(err_buf + err_used, chunk, copy);
        err_used += copy;
        err_buf[err_used] = 0;
      }
    }
    if (exited) {
      if (reads < 16) break;
      continue;
    }
    pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) {
      if (g_tmt_command_group) atomic_store(g_tmt_command_group, 0);
      exited = true;
      continue;
    }
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (g_tmt_interrupted != 0) {
      uint32_t int_grace = kill_grace_sec < 2 ? kill_grace_sec : 2;
      terminate_pgroup_graceful(pid, int_grace, true, &status,
                                err_pipe[0], err_buf, err_cap, &err_used);
      break;
    }
    if (timeout_sec > 0 && tmt_now_ms() >= deadline) {
      if (timed_out) *timed_out = true;
      bool escalated = terminate_pgroup_graceful(pid, kill_grace_sec, false, &status,
                                                 err_pipe[0], err_buf, err_cap, &err_used);
      if (grace_escalated) *grace_escalated = escalated;
      break;
    }
    struct timespec ts = {0, 2000000};
    nanosleep(&ts, NULL);
  }

  if (err_pipe[0] >= 0) close(err_pipe[0]);
  if (g_tmt_command_group) atomic_store(g_tmt_command_group, 0);
  if (g_tmt_interrupted != 0) return -1;
  if (timed_out && *timed_out) return 124;
  /* Encode POSIX signal termination as -(1000 + sig) to avoid colliding with -1 launch errors */
  int rc = WIFEXITED(status) ? WEXITSTATUS(status) :
           WIFSIGNALED(status) ? -(1000 + WTERMSIG(status)) : -1;
#endif
  if (verifier) {
    /* Flush a final unterminated line before returning the single best diagnostic. */
    if (diagnostics.length) scan_solver_diagnostics(&diagnostics, "\n", 1);
    if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s", diagnostics.failed ?
                                    "Z3 solver killed or out of memory" : diagnostics.excerpt);
    if (diagnostics.failed) return TMT_SOLVER_FAILURE;
  }
  return rc;
}

int tmt_run_cmd_timeout_ex(char *const argv[], const char *cwd,
                           uint32_t timeout_sec, uint32_t kill_grace_sec,
                           bool *timed_out, bool *grace_escalated,
                           char *err_buf, size_t err_cap) {
  return run_cmd_with_env(argv, cwd, NULL, timeout_sec, kill_grace_sec,
                          timed_out, grace_escalated, err_buf, err_cap);
}

int tmt_run_cmd_timeout(char *const argv[], const char *cwd,
                        uint32_t timeout_sec, uint32_t kill_grace_sec,
                        bool *timed_out,
                        char *err_buf, size_t err_cap) {
  return tmt_run_cmd_timeout_ex(argv, cwd, timeout_sec, kill_grace_sec,
                                timed_out, NULL, err_buf, err_cap);
}

#ifdef _WIN32
static char *build_win_env_block(const char *k1, const char *v1, const char *k2, const char *v2);
#endif

static int run_shell_with_env(const char *cmd, const char *cwd,
                                     const char *extra_env_key, const char *extra_env_val,
                                     const char *key2, const char *val2,
                                     uint32_t timeout_sec, uint32_t kill_grace_sec,
                                     bool *timed_out, bool *grace_escalated,
                                     char *err_buf, size_t err_cap) {
  if (timed_out) *timed_out = false;
  if (grace_escalated) *grace_escalated = false;
  if (err_buf && err_cap > 0) err_buf[0] = '\0';
#ifdef _WIN32
  char *env = NULL;
  if (extra_env_key && extra_env_key[0] && extra_env_val) {
    env = build_win_env_block(extra_env_key, extra_env_val, key2, val2);
    if (!env) return -1;
  }
  char *argv[] = {"cmd.exe", "/c", (char *)cmd, NULL};
  int rc = run_cmd_with_env(argv, cwd, env, timeout_sec, kill_grace_sec,
                            timed_out, grace_escalated, err_buf, err_cap);
  free(env);
  return rc;
#else
  int err_pipe[2] = {-1, -1};
  if (err_buf && err_cap > 0) {
    if (pipe(err_pipe) != 0) { err_pipe[0] = err_pipe[1] = -1; }
  }
  pid_t pid = fork_command();
  if (pid < 0) {
    if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
    return -1;
  }
  if (pid == 0) {
    if (g_tmt_interrupted) _exit(127);
    if (cwd && cwd[0]) {
      if (chdir(cwd) != 0) _exit(127);
    }
    if (extra_env_key && extra_env_key[0] && extra_env_val) {
      if (setenv(extra_env_key, extra_env_val, 1) != 0) _exit(127);
    }
    if (key2 && setenv(key2, val2, 1) != 0) _exit(127);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      if (err_pipe[1] >= 0) dup2(err_pipe[1], STDERR_FILENO);
      else dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    if (err_pipe[0] >= 0) close(err_pipe[0]);
    if (err_pipe[1] >= 0) close(err_pipe[1]);
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
  }

  if (err_pipe[1] >= 0) close(err_pipe[1]);
  if (err_pipe[0] >= 0) {
    int flags = fcntl(err_pipe[0], F_GETFL, 0);
    fcntl(err_pipe[0], F_SETFL, flags | O_NONBLOCK);
  }

  double deadline = tmt_now_ms() + (double)timeout_sec * 1000.0;
  int status = 0;
  size_t err_used = 0;
  for (;;) {
    drain_fd_nonblock(err_pipe[0], err_buf, err_cap, &err_used);
    pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) break;
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (g_tmt_interrupted != 0) {
      uint32_t int_grace = kill_grace_sec < 2 ? kill_grace_sec : 2;
      terminate_pgroup_graceful(pid, int_grace, true, &status,
                                err_pipe[0], err_buf, err_cap, &err_used);
      break;
    }
    if (timeout_sec > 0 && tmt_now_ms() >= deadline) {
      if (timed_out) *timed_out = true;
      bool escalated = terminate_pgroup_graceful(pid, kill_grace_sec, false, &status,
                                                 err_pipe[0], err_buf, err_cap, &err_used);
      if (grace_escalated) *grace_escalated = escalated;
      break;
    }
    struct timespec ts = {0, 2000000};
    nanosleep(&ts, NULL);
  }
  if (err_pipe[0] >= 0) {
    drain_fd_nonblock(err_pipe[0], err_buf, err_cap, &err_used);
    close(err_pipe[0]);
  }
  if (g_tmt_command_group) atomic_store(g_tmt_command_group, 0);
  if (g_tmt_interrupted != 0) return -1;
  if (timed_out && *timed_out) return 124;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return -(1000 + WTERMSIG(status));
  return -1;
#endif
}

int tmt_run_shell_timeout_capture_ex(const char *cmd, const char *cwd,
                                     const char *extra_env_key, const char *extra_env_val,
                                     uint32_t timeout_sec, uint32_t kill_grace_sec,
                                     bool *timed_out, bool *grace_escalated,
                                     char *err_buf, size_t err_cap) {
  return run_shell_with_env(cmd, cwd, extra_env_key, extra_env_val, NULL, NULL,
                            timeout_sec, kill_grace_sec, timed_out, grace_escalated, err_buf, err_cap);
}

int tmt_run_shell_mutant(const char *cmd, const char *cwd, const char *path, const char *rel,
                         uint32_t timeout_sec, uint32_t kill_grace_sec,
                         bool *timed_out, bool *grace_escalated, char *err_buf, size_t err_cap) {
  return run_shell_with_env(cmd, cwd, "TMT_MUTANT_FILE", path, "TMT_MUTANT_REL", rel,
                            timeout_sec, kill_grace_sec, timed_out, grace_escalated, err_buf, err_cap);
}

int tmt_run_shell_timeout_capture(const char *cmd, const char *cwd,
                                  const char *extra_env_key, const char *extra_env_val,
                                  uint32_t timeout_sec, uint32_t kill_grace_sec,
                                  bool *timed_out,
                                  char *err_buf, size_t err_cap) {
  return tmt_run_shell_timeout_capture_ex(cmd, cwd, extra_env_key, extra_env_val,
                                          timeout_sec, kill_grace_sec, timed_out, NULL,
                                          err_buf, err_cap);
}

int tmt_run_shell_timeout(const char *cmd, const char *cwd,
                          const char *extra_env_key, const char *extra_env_val,
                          uint32_t timeout_sec, uint32_t kill_grace_sec,
                          bool *timed_out) {
  return tmt_run_shell_timeout_capture_ex(cmd, cwd, extra_env_key, extra_env_val,
                                          timeout_sec, kill_grace_sec, timed_out, NULL, NULL, 0);
}

void tmt_utf8_truncate_inplace(char *s, size_t max_bytes) {
  if (!s) return;
  size_t len = strlen(s);
  if (len > max_bytes) {
    len = max_bytes;
    s[len] = '\0';
  }
  if (len == 0) return;
  /* Walk back over any incomplete trailing UTF-8 sequence */
  size_t pos = len;
  while (pos > 0 && ((unsigned char)s[pos - 1] & 0xC0) == 0x80) {
    pos--;
  }
  if (pos == 0) {
    s[0] = '\0';
    return;
  }
  unsigned char lead = (unsigned char)s[pos - 1];
  size_t expected = 1;
  if (lead < 0x80) expected = 1;
  else if (lead >= 0xC2 && lead <= 0xDF) expected = 2;
  else if (lead >= 0xE0 && lead <= 0xEF) expected = 3;
  else if (lead >= 0xF0 && lead <= 0xF4) expected = 4;
  else {
    /* Invalid lead byte */
    s[pos - 1] = '\0';
    return;
  }
  size_t actual = len - (pos - 1);
  if (actual < expected) {
    s[pos - 1] = '\0';
  }
}

void tmt_extract_stderr_excerpt(const char *raw, char *out, size_t out_cap) {
  if (!out || out_cap == 0) return;
  out[0] = '\0';
  if (!raw || !raw[0]) return;
  const char *p = raw;
  size_t used = 0;
  int lines = 0;
  while (*p && lines < 3 && used + 1 < out_cap) {
    const char *ls = p;
    while (*p && *p != '\n') p++;
    const char *le = p;
    if (*p == '\n') p++;
    while (ls < le && (*ls == ' ' || *ls == '\t' || *ls == '\r')) ls++;
    while (le > ls && (le[-1] == ' ' || le[-1] == '\t' || le[-1] == '\r')) le--;
    if (ls == le) continue;
    if (lines > 0) {
      if (used + 4 >= out_cap) break;
      out[used++] = ' ';
      out[used++] = '|';
      out[used++] = ' ';
    }
    size_t n = (size_t)(le - ls);
    if (n >= out_cap - used) n = out_cap - 1 - used;
    memcpy(out + used, ls, n);
    used += n;
    out[used] = '\0';
    lines++;
  }
  tmt_utf8_truncate_inplace(out, out_cap - 1);
}

#ifdef _WIN32
static char *build_win_env_block(const char *k1, const char *v1, const char *k2, const char *v2) {
  LPCH cur = GetEnvironmentStringsA();
  if (!cur) return NULL;
  size_t k1l = strlen(k1), k2l = k2 ? strlen(k2) : 0;
  size_t cap = 4096;
  char *out = (char *)malloc(cap);
  if (!out) { FreeEnvironmentStringsA(cur); return NULL; }
  size_t used = 0;
  for (const char *p = cur; *p; ) {
    size_t n = strlen(p);
    bool skip = (_strnicmp(p, k1, k1l) == 0 && p[k1l] == '=') ||
                (k2 && _strnicmp(p, k2, k2l) == 0 && p[k2l] == '=');
    if (!skip) {
      if (used + n + 2 > cap) {
        size_t ncap = (used + n + 2) * 2;
        char *nb = (char *)realloc(out, ncap);
        if (!nb) { free(out); FreeEnvironmentStringsA(cur); return NULL; }
        out = nb; cap = ncap;
      }
      memcpy(out + used, p, n + 1);
      used += n + 1;
    }
    p += n + 1;
  }
  FreeEnvironmentStringsA(cur);
  size_t e1l = k1l + 1 + strlen(v1) + 1;
  size_t e2l = k2 ? k2l + 1 + strlen(v2) + 1 : 0;
  if (used + e1l + e2l + 2 > cap) {
    char *nb = (char *)realloc(out, used + e1l + e2l + 2);
    if (!nb) { free(out); return NULL; }
    out = nb;
  }
  used += (size_t)snprintf(out + used, e1l, "%s=%s", k1, v1) + 1;
  if (k2) used += (size_t)snprintf(out + used, e2l, "%s=%s", k2, v2) + 1;
  out[used] = '\0';
  return out;
}

static int run_win_hook_with_env(const char *cmd, const char *cwd,
                                 const char *mid, const char *env_key, const char *rsn,
                                 uint32_t timeout_sec, bool *timed_out) {
  if (timed_out) *timed_out = false;
  char cmdline[1600];
  snprintf(cmdline, sizeof(cmdline), "cmd.exe /c %s", cmd);
  char *env_block = build_win_env_block("TMT_MUTANT_ID", mid, env_key, rsn);
  if (!env_block) return -1;
  STARTUPINFOA si;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof(pi));
  HANDLE job = CreateJobObjectA(NULL, NULL);
  if (!job) {
    free(env_block);
    return -1;
  }
  if (!CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                      env_block, (cwd && cwd[0]) ? cwd : NULL, &si, &pi)) {
    free(env_block);
    CloseHandle(job);
    return -1;
  }
  free(env_block);
  if (!AssignProcessToJobObject(job, pi.hProcess)) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(job);
    return -1;
  }
  ResumeThread(pi.hThread);
  DWORD wr = WaitForSingleObject(pi.hProcess, timeout_sec * 1000UL);
  if (wr == WAIT_TIMEOUT) {
    if (timed_out) *timed_out = true;
    if (job) TerminateJobObject(job, 124);
    TerminateProcess(pi.hProcess, 124);
    WaitForSingleObject(pi.hProcess, 5000);
  }
  DWORD ec = 1;
  GetExitCodeProcess(pi.hProcess, &ec);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  return (timed_out && *timed_out) ? 124 : (int)ec;
}
#endif

static void run_lifecycle_hook(const tmt_config *cfg, const char *cmd,
                               const char *flag_name, const char *env_key,
                               const char *mutant_id, const char *val, const char *val_label) {
  if (!cfg || !cmd || !cmd[0]) return;
  const char *mid = (mutant_id && mutant_id[0]) ? mutant_id : "unknown";
  const char *v = (val && val[0]) ? val : "unknown";
  uint32_t hook_to = cfg->kill_grace_sec + 10;
  if (hook_to < 10) hook_to = 10;
  if (hook_to > 60) hook_to = 60;
  bool hook_to_flag = false;
  char hook_err[256] = "";
  int rc = 0;
#ifdef _WIN32
  rc = run_win_hook_with_env(cmd, cfg->work_root, mid, env_key, v, hook_to, &hook_to_flag);
#else
  char wrapped[1536];
  snprintf(wrapped, sizeof(wrapped), "export %s='%s'; %s", env_key, v, cmd);
  rc = tmt_run_shell_timeout_capture(wrapped, cfg->work_root,
                                     "TMT_MUTANT_ID", mid,
                                     hook_to, cfg->kill_grace_sec, &hook_to_flag,
                                     hook_err, sizeof(hook_err));
#endif
  if (hook_to_flag) {
    fprintf(stderr, "warning: %s hook timed out after %us (mutant=%s, %s=%s)\n",
            flag_name, hook_to, mid, val_label, v);
  } else if (rc != 0) {
    size_t el = strlen(hook_err);
    while (el > 0 && (hook_err[el - 1] == '\n' || hook_err[el - 1] == '\r')) hook_err[--el] = '\0';
    tmt_utf8_truncate_inplace(hook_err, 160);
    if (hook_err[0]) {
      fprintf(stderr, "warning: %s hook exited %d (mutant=%s, %s=%s): %s\n",
              flag_name, rc, mid, val_label, v, hook_err);
    } else {
      fprintf(stderr, "warning: %s hook exited %d (mutant=%s, %s=%s)\n",
              flag_name, rc, mid, val_label, v);
    }
  }
}

void tmt_run_after_abnormal_exit(const tmt_config *cfg, const char *mutant_id, const char *reason) {
  if (!cfg || !cfg->after_abnormal_exit[0]) return;
  run_lifecycle_hook(cfg, cfg->after_abnormal_exit, "--after-abnormal-exit",
                     "TMT_ABNORMAL_REASON", mutant_id,
                     (reason && reason[0]) ? reason : "abnormal", "reason");
}

void tmt_run_after_failed_trial(const tmt_config *cfg, const char *mutant_id, const char *outcome) {
  if (!cfg || !cfg->after_failed_trial[0]) return;
#ifndef _WIN32
  if (g_tmt_interrupted != 0) return;
#endif
  run_lifecycle_hook(cfg, cfg->after_failed_trial, "--after-failed-trial",
                     "TMT_TRIAL_OUTCOME", mutant_id,
                     (outcome && outcome[0]) ? outcome : "failed", "outcome");
}

static bool ends_with(const char *s, const char *suffix) {
  size_t sl = strlen(s), sufl = strlen(suffix);
  return sl >= sufl && strcmp(s + sl - sufl, suffix) == 0;
}

static bool is_test_input_filename(const char *name) {
  if (!name || !name[0]) return false;
  return ends_with(name, ".c") || ends_with(name, ".h") ||
         ends_with(name, ".sh") || ends_with(name, ".py") ||
         ends_with(name, ".mk") || ends_with(name, ".fsti") ||
         ends_with(name, ".json") || ends_with(name, ".txt") ||
         ends_with(name, ".csv") || ends_with(name, ".tsv") ||
         ends_with(name, ".yaml") || ends_with(name, ".yml") ||
         ends_with(name, ".toml") || ends_with(name, ".xml") ||
         ends_with(name, ".sql") || ends_with(name, ".dat") ||
         ends_with(name, ".in") || ends_with(name, ".out") ||
         ends_with(name, ".expected") || ends_with(name, ".golden") ||
         strcmp(name, "Makefile") == 0 || strcmp(name, "makefile") == 0 ||
         strcmp(name, "GNUmakefile") == 0 || strcmp(name, "CMakeLists.txt") == 0;
}

static bool util_dir_name_eq(const char *a, const char *b) {
#ifdef _WIN32
  return _stricmp(a, b) == 0;
#else
  return strcmp(a, b) == 0;
#endif
}

static bool is_known_tool_state_dir(const char *name) {
  return util_dir_name_eq(name, ".git") || util_dir_name_eq(name, ".worktree") ||
         util_dir_name_eq(name, ".claude") || util_dir_name_eq(name, ".vscode") ||
         util_dir_name_eq(name, ".idea") || util_dir_name_eq(name, ".cache") ||
         util_dir_name_eq(name, ".lake") || util_dir_name_eq(name, ".tmt") ||
         util_dir_name_eq(name, ".next") || util_dir_name_eq(name, ".nuxt") ||
         util_dir_name_eq(name, ".turbo") || util_dir_name_eq(name, ".pytest_cache") ||
         util_dir_name_eq(name, ".mypy_cache") || util_dir_name_eq(name, ".ruff_cache") ||
         util_dir_name_eq(name, "__pycache__") || util_dir_name_eq(name, "node_modules");
}

static bool is_root_only_output_dir(const char *name) {
  return util_dir_name_eq(name, "build") || util_dir_name_eq(name, "docs.local") ||
         util_dir_name_eq(name, "target");
}

static bool is_skipped_hash_dir(const char *name, int depth) {
  if (is_known_tool_state_dir(name)) return true;
  if (depth == 0 && is_root_only_output_dir(name)) return true;
  return false;
}

typedef struct {
  char **items;
  size_t count;
  size_t cap;
} path_vec;

static bool path_vec_push(path_vec *v, const char *s) {
  if (v->count >= v->cap) {
    size_t ncap = v->cap ? v->cap * 2 : 128;
    char **ni = (char **)realloc(v->items, ncap * sizeof(char *));
    if (!ni) return false;
    v->items = ni;
    v->cap = ncap;
  }
  size_t n = strlen(s);
  char *dup = (char *)malloc(n + 1);
  if (!dup) return false;
  memcpy(dup, s, n + 1);
  v->items[v->count++] = dup;
  return true;
}

static void collect_test_input_files(const char *dir, const char *work_root,
                                     const char *skip1, const char *skip2, const char *skip3,
                                     path_vec *out, int depth) {
  if (depth > 32) return;
#ifdef _WIN32
  char pat[TMT_MAX_PATH];
  int pn = snprintf(pat, sizeof(pat), "%s\\*", dir);
  if (pn < 0 || (size_t)pn >= sizeof(pat)) return;
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
    bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    char child[TMT_MAX_PATH];
    int cn = snprintf(child, sizeof(child), "%s/%s", dir, fd.cFileName);
    if (cn < 0 || (size_t)cn >= sizeof(child)) continue;
    if (is_dir) {
      if (is_skipped_hash_dir(fd.cFileName, depth)) continue;
      collect_test_input_files(child, work_root, skip1, skip2, skip3, out, depth + 1);
    } else if (is_test_input_filename(fd.cFileName)) {
      char norm[TMT_MAX_PATH];
      tmt_normalize_display_path(work_root, child, norm, sizeof(norm));
      if ((skip1 && skip1[0] && strcmp(norm, skip1) == 0) ||
          (skip2 && skip2[0] && strcmp(norm, skip2) == 0) ||
          (skip3 && skip3[0] && strcmp(norm, skip3) == 0)) continue;
      path_vec_push(out, child);
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
#else
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    char child[TMT_MAX_PATH];
    int cn = snprintf(child, sizeof(child), "%s/%s", dir, ent->d_name);
    if (cn < 0 || (size_t)cn >= sizeof(child)) continue;
    struct stat st;
    if (lstat(child, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (is_skipped_hash_dir(ent->d_name, depth)) continue;
      collect_test_input_files(child, work_root, skip1, skip2, skip3, out, depth + 1);
    } else if (S_ISREG(st.st_mode) && is_test_input_filename(ent->d_name)) {
      char norm[TMT_MAX_PATH];
      tmt_normalize_display_path(work_root, child, norm, sizeof(norm));
      if ((skip1 && skip1[0] && strcmp(norm, skip1) == 0) ||
          (skip2 && skip2[0] && strcmp(norm, skip2) == 0) ||
          (skip3 && skip3[0] && strcmp(norm, skip3) == 0)) continue;
      path_vec_push(out, child);
    }
  }
  closedir(d);
#endif
}

static int cmp_str_ptr(const void *a, const void *b) {
  const char *sa = *(const char *const *)a;
  const char *sb = *(const char *const *)b;
  return strcmp(sa, sb);
}

tmt_hash_file_status tmt_hash_file_digest(const char *path, uint64_t *digest_out, uint64_t *size_out) {
  if (digest_out) *digest_out = tmt_fnv1a64_init();
  if (size_out) *size_out = 0;
  if (!path || !path[0]) return TMT_HASH_ERROR;
#ifdef _WIN32
  struct stat st;
  if (stat(path, &st) != 0) {
    return (errno == ENOENT) ? TMT_HASH_MISSING : TMT_HASH_ERROR;
  }
  if (!S_ISREG(st.st_mode)) {
    return TMT_HASH_ERROR;
  }
  FILE *fp = fopen(path, "rb");
  if (!fp) {
    return (errno == ENOENT) ? TMT_HASH_MISSING : TMT_HASH_ERROR;
  }
#else
  int fd = open(path, O_RDONLY | O_NONBLOCK);
  if (fd < 0) {
    return (errno == ENOENT) ? TMT_HASH_MISSING : TMT_HASH_ERROR;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return TMT_HASH_ERROR;
  }
  FILE *fp = fdopen(fd, "rb");
  if (!fp) {
    close(fd);
    return TMT_HASH_ERROR;
  }
#endif
  uint64_t h = tmt_fnv1a64_init();
  uint64_t total = 0;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
    h = tmt_fnv1a64_update(h, buf, n);
    total += (uint64_t)n;
  }
  bool read_err = ferror(fp) != 0;
  fclose(fp);
  if (read_err) return TMT_HASH_ERROR;
  if (digest_out) *digest_out = h;
  if (size_out) *size_out = total;
  return TMT_HASH_OK;
}

/* Hash the local F* search space without invoking --dep on a checkpoint hit.
   Include interfaces and possible callers even when only one target was selected. */
bool tmt_hash_proof_inputs(tmt_config *cfg, uint64_t *hash, char *err, size_t err_cap) {
  path_vec dirs = {0}, inputs = {0}, roots = {0};
  bool ok = false;
  const char *problem = "out of memory collecting F* inputs";
  if (hash) {
    uint64_t digest;
    if (tmt_hash_file_digest(cfg->fstar_exe, &digest, NULL) != TMT_HASH_OK) {
      problem = "cannot fingerprint F* executable; pass --fstar PATH or set FSTAR_EXE";
      goto done;
    }
    *hash = tmt_fnv1a64_update(*hash, (const char *)&digest, sizeof(digest));
    for (uint32_t i = 0; i < cfg->checkpoint_input_count; i++) {
      digest = 0;
      tmt_hash_file_status status = tmt_hash_file_digest(cfg->checkpoint_inputs[i], &digest, NULL);
      if (status == TMT_HASH_ERROR) {
        snprintf(err, err_cap, "cannot read --checkpoint-input '%s'", cfg->checkpoint_inputs[i]);
        problem = NULL;
        goto done;
      }
      *hash = tmt_fnv1a64_update(*hash, (const char *)&status, sizeof(status));
      *hash = tmt_fnv1a64_update(*hash, (const char *)&digest, sizeof(digest));
    }
  }
  /* The implicit working directory is flat. Explicit roots are recursive
     unless fstar.include supplies a list of new roots relative to that file. */
  size_t prefix = strlen(cfg->work_root);
  for (uint32_t i = 0; i < cfg->proof_dir_count; i++) {
    if (!path_vec_push(&roots, cfg->proof_dirs[i])) goto done;
  }
  if (!path_vec_push(&roots, cfg->work_root)) goto done;
  for (size_t i = 0; i < roots.count; i++) {
    const char *dir = roots.items[i];
    bool seen = false;
    for (size_t j = 0; j < i; j++) {
      if (!strcmp(dir, roots.items[j])) { seen = true; break; }
    }
    if (seen) continue;
    char manifest[TMT_MAX_PATH];
    int len = snprintf(manifest, sizeof(manifest), "%s/fstar.include", dir);
    if (len < 0 || (size_t)len >= sizeof(manifest)) {
      problem = "F* include path too long";
      goto done;
    }
    if (tmt_file_exists(manifest)) {
      size_t size;
      char *data = tmt_read_file(manifest, &size);
      if (!data || memchr(data, 0, size)) {
        free(data);
        problem = "cannot read fstar.include";
        goto done;
      }
      size_t line_no = 0;
      for (char *line = data; *line;) {
        line_no++;
        char *end = line + strcspn(line, "\r\n");
        char *next = *end ? end + 1 : end;
        if (*end == '\r' && *next == '\n') next++;
        while (line < end && isspace((unsigned char)*line)) line++;
        while (end > line && isspace((unsigned char)end[-1])) end--;
        *end = 0;
        if (*line && *line != '#') {
          char path[TMT_MAX_PATH], resolved[PATH_MAX];
          int n = snprintf(path, sizeof(path), "%s/%s", dir, line);
          struct stat st;
          int error = 0;
          if (n < 0 || (size_t)n >= sizeof(path)) error = ENAMETOOLONG;
          else if (stat(path, &st) != 0) error = errno;
          else if (!S_ISDIR(st.st_mode)) error = ENOTDIR;
#ifdef _WIN32
          else if (!_fullpath(resolved, path, sizeof(resolved))) error = errno;
#else
          else if (!realpath(path, resolved) || access(resolved, R_OK | X_OK) != 0) error = errno;
#endif
          if (TmtPulseTypes_missing_include(error, ENOENT, ENOTDIR)) {
            /* Even an empty directory appearing later must invalidate reuse. */
            if (hash) {
              const char *key = !strncmp(path, cfg->work_root, prefix) && path[prefix] == '/' ? path + prefix + 1 : path;
              *hash = tmt_fnv1a64_update(*hash, "missing", sizeof("missing"));
              *hash = tmt_fnv1a64_update(*hash, key, strlen(key) + 1);
            }
          } else if (error || !path_vec_push(&roots, resolved)) {
            snprintf(err, err_cap, "%s:%zu: cannot resolve directory '%s': %s",
                     manifest, line_no, line, strerror(error ? error : ENOMEM));
            problem = NULL;
            free(data);
            goto done;
          }
        }
        line = next;
      }
      free(data);
    }
    if (!path_vec_push(&dirs, dir)) goto done;
  }
  /* Scan the external cache separately, even if it is also an include. */
  for (size_t i = 0; i < dirs.count + (cfg->cache_dir[0] != 0); i++) {
    bool cache = i == dirs.count;
    const char *dir = cache ? cfg->cache_dir : dirs.items[i];
    bool recursive = !cache;
    if (!cache) {
      bool seen = false;
      for (size_t j = 0; j < i; j++) {
        if (!strcmp(dir, dirs.items[j])) { seen = true; break; }
      }
      if (seen || (cfg->scratch_dir && !strcmp(dir, cfg->scratch_dir))) continue;
      for (size_t j = 0; j < roots.count; j++) {
        if (strcmp(dir, roots.items[j])) continue;
        char manifest[TMT_MAX_PATH + 16];
        snprintf(manifest, sizeof(manifest), "%s/fstar.include", dir);
        recursive = j != cfg->proof_dir_count && !tmt_file_exists(manifest);
        break;
      }
    }
    bool complete = true;
#ifdef _WIN32
    char pattern[TMT_MAX_PATH + 4];
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE d = FindFirstFileA(pattern, &fd);
    if (d == INVALID_HANDLE_VALUE) {
      DWORD code = GetLastError();
      if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) continue;
      problem = "cannot open F* input directory";
      goto done;
    }
    do {
      const char *name = fd.cFileName;
#else
    DIR *d = opendir(dir);
    if (!d) {
      if (errno == ENOENT) continue;
      problem = "cannot open F* input directory";
      goto done;
    }
    struct dirent *ent;
    while ((errno = 0, ent = readdir(d)) != NULL) {
      const char *name = ent->d_name;
#endif
      if (name[0] == '.') continue;
      bool input = cache ? ends_with(name, ".checked") :
        ends_with(name, ".fst") || ends_with(name, ".fsti") || !strcmp(name, "fstar.include");
      if (!recursive && !input) continue;
      char path[TMT_MAX_PATH];
      int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
      if (n < 0 || (size_t)n >= sizeof(path)) { complete = false; break; }
      if (recursive && tmt_dir_exists(path)) {
        char resolved[PATH_MAX];
#ifdef _WIN32
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !_fullpath(resolved, path, sizeof(resolved))) { complete = false; break; }
#else
        if (!realpath(path, resolved)) { complete = false; break; }
#endif
        if (!path_vec_push(&dirs, resolved)) { complete = false; break; }
      } else if (input && !path_vec_push(&inputs, path)) {
        complete = false;
        break;
      }
#ifdef _WIN32
    } while (FindNextFileA(d, &fd));
    complete = complete && GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(d);
#else
    }
    complete = complete && errno == 0;
    closedir(d);
#endif
    if (!complete) {
      problem = "incomplete F* input directory scan";
      goto done;
    }
  }
  if (inputs.count > 1) qsort(inputs.items, inputs.count, sizeof(*inputs.items), cmp_str_ptr);
  for (size_t i = 0; hash && i < inputs.count; i++) {
    const char *path = inputs.items[i];
    uint64_t digest;
    if (tmt_hash_file_digest(path, &digest, NULL) != TMT_HASH_OK) {
      snprintf(err, err_cap, "cannot fingerprint F* input '%s'", path);
      problem = NULL;
      goto done;
    }
    const char *key = !strncmp(path, cfg->work_root, prefix) && path[prefix] == '/' ? path + prefix + 1 : path;
    *hash = tmt_fnv1a64_update(*hash, key, strlen(key) + 1);
    *hash = tmt_fnv1a64_update(*hash, (const char *)&digest, sizeof(digest));
  }
  if (!cfg->proof_inputs) {
    cfg->proof_inputs = inputs.items;
    cfg->proof_input_count = inputs.count;
    inputs = (path_vec){0};
  }
  ok = true;
done:
  if (!ok && problem) snprintf(err, err_cap, "%s", problem);
  for (size_t i = 0; i < roots.count; i++) free(roots.items[i]);
  free(roots.items);
  for (size_t i = 0; i < dirs.count; i++) free(dirs.items[i]);
  for (size_t i = 0; i < inputs.count; i++) free(inputs.items[i]);
  free(dirs.items);
  free(inputs.items);
  return ok;
}

uint64_t tmt_hash_workspace_test_inputs(uint64_t h, const char *work_root,
                                        const char *skip_path1,
                                        const char *skip_path2,
                                        const char *skip_path3) {
  if (!work_root || !work_root[0]) return h;
  char s1[TMT_MAX_PATH] = "", s2[TMT_MAX_PATH] = "", s3[TMT_MAX_PATH] = "";
  if (skip_path1 && skip_path1[0]) tmt_normalize_display_path(work_root, skip_path1, s1, sizeof(s1));
  if (skip_path2 && skip_path2[0]) tmt_normalize_display_path(work_root, skip_path2, s2, sizeof(s2));
  if (skip_path3 && skip_path3[0]) tmt_normalize_display_path(work_root, skip_path3, s3, sizeof(s3));

  path_vec vec = {0};
  collect_test_input_files(work_root, work_root, s1, s2, s3, &vec, 0);
  if (vec.count > 1) qsort(vec.items, vec.count, sizeof(char *), cmp_str_ptr);
  for (size_t i = 0; i < vec.count; i++) {
    char norm[TMT_MAX_PATH];
    tmt_normalize_display_path(work_root, vec.items[i], norm, sizeof(norm));
    uint64_t fdigest = 0, fsize = 0;
    tmt_hash_file_status st = tmt_hash_file_digest(vec.items[i], &fdigest, &fsize);
    char hdr[96];
    int hl = snprintf(hdr, sizeof(hdr), "F:%zu:%llu:%016llx:%d:",
                      strlen(norm), (unsigned long long)fsize,
                      (unsigned long long)fdigest, (int)st);
    if (hl > 0) h = tmt_fnv1a64_update(h, hdr, (size_t)hl);
    h = tmt_fnv1a64_update(h, norm, strlen(norm));
    h = tmt_fnv1a64_update(h, "\0", 1);
    free(vec.items[i]);
  }
  free(vec.items);
  return h;
}

static bool dirs_are_same_path(const char *a, const char *b) {
  if (!a || !a[0] || !b || !b[0]) return false;
#ifdef _WIN32
  char ra[TMT_MAX_PATH], rb[TMT_MAX_PATH];
  const char *na = _fullpath(ra, a, sizeof(ra)) ? ra : a;
  const char *nb = _fullpath(rb, b, sizeof(rb)) ? rb : b;
  return _stricmp(na, nb) == 0;
#else
  char ra[PATH_MAX], rb[PATH_MAX];
  const char *na = realpath(a, ra) ? ra : a;
  const char *nb = realpath(b, rb) ? rb : b;
  return strcmp(na, nb) == 0;
#endif
}

static bool collect_fst_files_rec(const char *work_root, const char *path,
                                  char files[][TMT_MAX_PATH],
                                  uint32_t *count, uint32_t max_files, bool *overflowed,
                                  tmt_collect_stats *stats, bool is_top_level) {
  struct stat st;
  if (stat(path, &st) != 0) return false;
  if (S_ISREG(st.st_mode)) {
    if (ends_with(path, ".fst")) {
      if (stats) stats->fst_count++;
      if (stats && stats->keys) {
        char key[TMT_MAX_PATH];
        tmt_normalize_display_path(work_root, path, key, sizeof(key));
        for (uint32_t i = 0; i < *count; i++) {
          if (strcmp(stats->keys[i], key)) continue;
          if (strcmp(path, files[i]) < 0) snprintf(files[i], TMT_MAX_PATH, "%s", path);
          return true;
        }
        if (*count < max_files) strcpy(stats->keys[*count], key);
      }
      if (*count < max_files) {
        snprintf(files[*count], TMT_MAX_PATH, "%s", path);
        (*count)++;
      } else if (overflowed) {
        *overflowed = true;
      }
    } else if (ends_with(path, ".fsti")) {
      if (stats) {
        stats->fsti_count++;
        if (is_top_level) stats->explicit_fsti_targets++;
      }
    } else if (is_top_level && stats) {
      stats->explicit_non_fst_targets++;
    }
    return true;
  }
  if (S_ISDIR(st.st_mode)) {
    const char *root_ref = (work_root && work_root[0]) ? work_root : ".";
    bool at_work_root = dirs_are_same_path(path, root_ref);
#ifdef _WIN32
    char pat[TMT_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
      if (fd.cFileName[0] == '.') continue;
      if (util_dir_name_eq(fd.cFileName, "node_modules")) continue;
      if (at_work_root && is_root_only_output_dir(fd.cFileName)) continue;
      char child[TMT_MAX_PATH];
      snprintf(child, sizeof(child), "%s/%s", path, fd.cFileName);
      collect_fst_files_rec(work_root, child, files, count, max_files, overflowed, stats, false);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return true;
#else
    DIR *d = opendir(path);
    if (!d) return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.') continue;
      if (util_dir_name_eq(ent->d_name, "node_modules")) continue;
      if (at_work_root && is_root_only_output_dir(ent->d_name)) continue;
      char child[TMT_MAX_PATH];
      snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
      collect_fst_files_rec(work_root, child, files, count, max_files, overflowed, stats, false);
    }
    closedir(d);
    return true;
#endif
  }
  return false;
}

bool tmt_collect_fst_files_in_root(const char *work_root, const char *path,
                                   char files[][TMT_MAX_PATH],
                                   uint32_t *count, uint32_t max_files, bool *overflowed,
                                   tmt_collect_stats *stats) {
  return collect_fst_files_rec(work_root, path, files, count, max_files, overflowed, stats, true);
}

bool tmt_collect_fst_files_ex(const char *path, char files[][TMT_MAX_PATH],
                              uint32_t *count, uint32_t max_files, bool *overflowed,
                              tmt_collect_stats *stats) {
  return collect_fst_files_rec(".", path, files, count, max_files, overflowed, stats, true);
}

bool tmt_collect_fst_files(const char *path, char files[][TMT_MAX_PATH],
                           uint32_t *count, uint32_t max_files, bool *overflowed) {
  return collect_fst_files_rec(".", path, files, count, max_files, overflowed, NULL, true);
}

/* ---------- Working-tree drift detection & optional --clean-created ---------- */

#define TMT_WT_MAX_ENTRIES 65536
#define TMT_WT_MAX_DEPTH 32

static bool wt_path_eq(const char *a, const char *b) {
#ifdef _WIN32
  return _stricmp(a, b) == 0;
#else
  return strcmp(a, b) == 0;
#endif
}

/* All report formats share stdout. Compare file identities for existing aliases
   and resolve parent directories before either output file has been created. */
bool tmt_validate_output_paths(const tmt_config *cfg, FILE *checkpoint, char *err, size_t err_cap) {
  /* Keep role numbers in sync with TmtPulseTypes.output_collision. Only the
     first five endpoints can write, so all input slots reuse one buffer. */
  enum { CHECKPOINT, BASELINE_OUT, REPORT, DIAGNOSTICS, LOCK, BASELINE_IN, INPUT, SLOTS };
  char lock_path[TMT_MAX_PATH + 5] = "";
  if (cfg->baseline_out[0]) snprintf(lock_path, sizeof(lock_path), "%s.lock", cfg->baseline_out);
  const char *paths[] = {cfg->checkpoint_path, cfg->baseline_out, NULL, NULL, lock_path, cfg->baseline_in,
                         cfg->c_file, cfg->project_config, cfg->fstar_exe, cfg->krml_exe, cfg->explain_from};
  const char *labels[] = {"--checkpoint", "--write-baseline", "report stdout", "stderr", "baseline lock", "--baseline",
                          "--c-file", "project config", "--fstar", "--krml", "--from"};
  const size_t fixed = sizeof(paths) / sizeof(paths[0]);
  const size_t prior = fixed + cfg->checkpoint_input_count;
  const size_t targets = prior + cfg->skip_killed_from_count;
  const size_t sources = targets + cfg->target_count;
  const size_t proof = sources + cfg->source_count;
  uint64_t dev[SLOTS], ino[SLOTS];
  bool known[SLOTS] = {false};
  char message[256] = "";
  bool unsafe_err = false, unsafe_out = false;
#ifdef _WIN32
  char names[SLOTS][TMT_MAX_PATH] = {{0}};
#else
  char names[SLOTS][PATH_MAX + TMT_MAX_PATH] = {{0}};
#endif
  for (size_t k = 0; k < proof + cfg->proof_input_count; k++) {
    size_t i = k < INPUT ? k : INPUT;
    const char *path = k < fixed ? paths[k] :
        k < prior ? cfg->checkpoint_inputs[k - fixed] :
        k < targets ? cfg->skip_killed_from[k - prior] :
        k < sources ? cfg->targets[k - targets] :
        k < proof ? cfg->source_files[k - sources] : cfg->proof_inputs[k - proof];
    const char *label = k < fixed ? labels[k] : k < prior ? "--checkpoint-input" :
                        k < targets ? "--skip-killed-from" : "F* input";
    if (!path && i != REPORT && i != DIAGNOSTICS) continue;
    names[i][0] = 0;
    known[i] = false;
    bool opened = i == CHECKPOINT && checkpoint;
    if (path && !path[0]) continue;
#ifdef _WIN32
    if (path && !_fullpath(names[i], path, sizeof(names[i]))) snprintf(names[i], sizeof(names[i]), "%s", path);
    HANDLE h = opened ? (HANDLE)_get_osfhandle(_fileno(checkpoint)) : path ? CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  NULL, OPEN_EXISTING, 0, NULL) :
                      GetStdHandle(i == REPORT ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    BY_HANDLE_FILE_INFORMATION info;
    if (h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_DISK && GetFileInformationByHandle(h, &info)) {
      dev[i] = info.dwVolumeSerialNumber;
      ino[i] = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
      known[i] = true;
    }
    if (!opened && path && h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
    struct stat st;
    if ((opened ? fstat(fileno(checkpoint), &st) : path ? stat(path, &st) : fstat(i == REPORT ? STDOUT_FILENO : STDERR_FILENO, &st)) == 0 &&
        S_ISREG(st.st_mode)) {
      dev[i] = st.st_dev;
      ino[i] = st.st_ino;
      known[i] = true;
    }
#ifdef __APPLE__
    bool fold_case = false;
#endif
    if (path && (i < INPUT || !known[i])) {
      char parent[TMT_MAX_PATH], resolved[PATH_MAX];
      const char *slash = strrchr(path, '/');
      if (slash) snprintf(parent, sizeof(parent), "%.*s", (int)(slash - path + 1), path);
      else strcpy(parent, ".");
      if (realpath(parent, resolved)) {
        snprintf(names[i], sizeof(names[i]), "%s/%s", resolved, slash ? slash + 1 : path);
#ifdef __APPLE__
        if (!known[i]) fold_case = pathconf(resolved, _PC_CASE_SENSITIVE) == 0;
#endif
      } else {
        snprintf(names[i], sizeof(names[i]), "%s", path);
      }
    }
#endif
    if (opened && !known[i]) return false;
    /* Reserve the lock namespace across invocations as well. A rename
       over B.lock would split writers between the old and new inodes. */
    if (i == BASELINE_OUT || i == CHECKPOINT) {
      size_t n = strlen(path);
#ifdef __APPLE__
      if (n >= 5 && !strcasecmp(path + n - 5, ".lock"))
#else
      if (n >= 5 && util_dir_name_eq(path + n - 5, ".lock"))
#endif
        snprintf(message, sizeof(message), "output collision: .lock is reserved for baseline locks");
    }
    for (size_t j = 0; j < i && j < BASELINE_IN; j++) {
      bool same_name = names[i][0] && wt_path_eq(names[i], names[j]);
#ifdef __APPLE__
      if (fold_case && !known[j] && !strcasecmp(names[i], names[j])) same_name = true;
#endif
      bool same_file = known[i] && known[j] && dev[i] == dev[j] && ino[i] == ino[j];
      if (!TmtPulseTypes_output_collision((uint32_t)j, (uint32_t)i, same_name, same_file)) continue;
      unsafe_err |= i == DIAGNOSTICS || j == DIAGNOSTICS;
      unsafe_out |= i == REPORT || j == REPORT;
      snprintf(message, sizeof(message), "output collision between %s and %s", labels[j], label);
    }
  }
  if (!message[0]) return true;
  /* A late collision can also be followed by progress, error and report writes. */
#ifdef _WIN32
  const char *null_device = "NUL";
#else
  const char *null_device = "/dev/null";
#endif
  if (unsafe_err && !freopen(null_device, "w", stderr)) _Exit(1);
  if (unsafe_out && !freopen(null_device, "w", stdout)) _Exit(1);
  if (err) snprintf(err, err_cap, "%s", message);
  else if (!unsafe_err) fprintf(stderr, "error: %s\n", message);
  return false;
}

static bool wt_skip_dir(const char *name, int depth) {
  if (wt_path_eq(name, ".git") || wt_path_eq(name, ".worktree") ||
      wt_path_eq(name, ".claude") || wt_path_eq(name, ".lake") ||
      wt_path_eq(name, "node_modules")) {
    return true;
  }
  if (depth == 0 &&
      (wt_path_eq(name, "build") || wt_path_eq(name, "docs.local") ||
       wt_path_eq(name, "target"))) {
    return true;
  }
  return false;
}

static void wt_lexical_normalize_rel(const char *in, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  if (!in || !in[0]) return;
  char buf[TMT_MAX_PATH];
  snprintf(buf, sizeof(buf), "%s", in);
  for (char *p = buf; *p; p++) { if (*p == '\\') *p = '/'; }
  const char *segs[128];
  size_t nseg = 0;
  char *p = buf;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    char *s = p;
    while (*p && *p != '/') p++;
    if (*p == '/') *p++ = '\0';
    if (strcmp(s, ".") == 0) continue;
    if (strcmp(s, "..") == 0) {
      if (nseg == 0) { out[0] = '\0'; return; } /* escapes work_root */
      nseg--;
      continue;
    }
    if (nseg < 128) segs[nseg++] = s;
  }
  size_t used = 0;
  for (size_t i = 0; i < nseg; i++) {
    int n = snprintf(out + used, cap - used, "%s%s", i > 0 ? "/" : "", segs[i]);
    if (n < 0 || used + (size_t)n >= cap) { out[0] = '\0'; return; }
    used += (size_t)n;
  }
}

static bool wt_get_file_id_path(const char *abs_path, uint64_t *dev_out, uint64_t *ino_out) {
  if (!abs_path || !abs_path[0]) return false;
#ifdef _WIN32
  HANDLE h = CreateFileA(abs_path, 0,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
  if (h == INVALID_HANDLE_VALUE) return false;
  BY_HANDLE_FILE_INFORMATION info;
  BOOL ok = GetFileInformationByHandle(h, &info);
  CloseHandle(h);
  if (!ok) return false;
  if (dev_out) *dev_out = (uint64_t)info.dwVolumeSerialNumber;
  if (ino_out) *ino_out = ((uint64_t)info.nFileIndexHigh << 32) | (uint64_t)info.nFileIndexLow;
  return true;
#else
  struct stat st;
  if (lstat(abs_path, &st) != 0) return false;
  if (dev_out) *dev_out = (uint64_t)st.st_dev;
  if (ino_out) *ino_out = (uint64_t)st.st_ino;
  return true;
#endif
}

static void wt_normalize_rel_path(const char *work_root, const char *path, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  if (!path || !path[0]) return;
#ifdef _WIN32
  char real_root[TMT_MAX_PATH], real_path[TMT_MAX_PATH];
  if (work_root && work_root[0] &&
      _fullpath(real_root, work_root, sizeof(real_root)) &&
      _fullpath(real_path, path, sizeof(real_path))) {
    size_t rlen = strlen(real_root);
    while (rlen > 0 && (real_root[rlen - 1] == '\\' || real_root[rlen - 1] == '/')) rlen--;
    if (_strnicmp(real_path, real_root, rlen) == 0 &&
        (real_path[rlen] == '\\' || real_path[rlen] == '/')) {
      wt_lexical_normalize_rel(real_path + rlen + 1, out, cap);
      return;
    }
    return;
  }
#else
  char real_root[PATH_MAX], real_path[PATH_MAX];
  const char *root_abs = (work_root && work_root[0] && realpath(work_root, real_root)) ? real_root : work_root;
  if (root_abs && root_abs[0]) {
    size_t rlen = strlen(root_abs);
    while (rlen > 1 && root_abs[rlen - 1] == '/') rlen--;
    if (realpath(path, real_path)) {
      if (strncmp(real_path, root_abs, rlen) == 0 && real_path[rlen] == '/') {
        wt_lexical_normalize_rel(real_path + rlen + 1, out, cap);
        return;
      }
      return;
    }
    /* File may not exist yet: resolve parent directory via realpath */
    const char *slash = strrchr(path, '/');
    char parent[TMT_MAX_PATH];
    const char *base = path;
    if (slash) {
      size_t plen = (size_t)(slash - path);
      if (plen == 0) snprintf(parent, sizeof(parent), "/");
      else {
        if (plen >= sizeof(parent)) plen = sizeof(parent) - 1;
        memcpy(parent, path, plen);
        parent[plen] = '\0';
      }
      base = slash + 1;
    } else {
      snprintf(parent, sizeof(parent), ".");
    }
    char real_parent[PATH_MAX];
    if (base[0] && realpath(parent, real_parent)) {
      size_t rplen = strlen(real_parent);
      while (rplen > 1 && real_parent[rplen - 1] == '/') rplen--;
      if (strcmp(real_parent, root_abs) == 0) {
        wt_lexical_normalize_rel(base, out, cap);
        return;
      }
      if (strncmp(real_parent, root_abs, rlen) == 0 && real_parent[rlen] == '/') {
        char joined[TMT_MAX_PATH];
        snprintf(joined, sizeof(joined), "%s/%s", real_parent + rlen + 1, base);
        wt_lexical_normalize_rel(joined, out, cap);
        return;
      }
    }
    if (work_root && work_root[0]) {
      size_t wlen = strlen(work_root);
      while (wlen > 1 && work_root[wlen - 1] == '/') wlen--;
      if (strncmp(path, work_root, wlen) == 0 && path[wlen] == '/') {
        wt_lexical_normalize_rel(path + wlen + 1, out, cap);
        return;
      }
    }
    if (path[0] == '/') {
      if (strncmp(path, root_abs, rlen) == 0 && path[rlen] == '/') {
        wt_lexical_normalize_rel(path + rlen + 1, out, cap);
      }
      return;
    }
  }
#endif
  wt_lexical_normalize_rel(path, out, cap);
}

static void wt_add_skip_id(tmt_wt_snapshot *snap, uint64_t dev, uint64_t ino) {
  if (!snap || snap->skip_id_count >= 8) return;
  for (size_t i = 0; i < snap->skip_id_count; i++) {
    if (snap->skip_ids[i].dev == dev && snap->skip_ids[i].ino == ino) return;
  }
  snap->skip_ids[snap->skip_id_count].dev = dev;
  snap->skip_ids[snap->skip_id_count].ino = ino;
  snap->skip_id_count++;
}

static void wt_add_skip_path(tmt_wt_snapshot *snap, const char *work_root, const char *path) {
  if (!snap || !path || !path[0]) return;
  uint64_t dev = 0, ino = 0;
  if (wt_get_file_id_path(path, &dev, &ino)) {
    wt_add_skip_id(snap, dev, ino);
  }
  if (snap->skip_path_count >= 10) return;
  char norm[TMT_MAX_PATH];
  wt_normalize_rel_path(work_root, path, norm, sizeof(norm));
  if (!norm[0] || norm[0] == '/') return;
  for (size_t i = 0; i < snap->skip_path_count; i++) {
    if (wt_path_eq(snap->skip_paths[i], norm)) return;
  }
  snprintf(snap->skip_paths[snap->skip_path_count++], TMT_MAX_PATH, "%s", norm);
}

static void wt_record_raw_skip(tmt_wt_snapshot *snap, const char *path) {
  if (!snap || !path || !path[0] || snap->raw_skip_count >= 4) return;
  snprintf(snap->raw_skip_paths[snap->raw_skip_count++], TMT_MAX_PATH, "%s", path);
}

static bool wt_is_skipped_rel(const tmt_wt_snapshot *snap, const char *rel) {
  if (!snap || !rel || !rel[0]) return false;
  for (size_t i = 0; i < snap->skip_path_count; i++) {
    if (wt_path_eq(snap->skip_paths[i], rel)) return true;
  }
  return false;
}

static bool wt_is_skipped_id(const tmt_wt_snapshot *snap, bool has_id, uint64_t dev, uint64_t ino) {
  if (!snap || !has_id) return false;
  for (size_t i = 0; i < snap->skip_id_count; i++) {
    if (snap->skip_ids[i].dev == dev && snap->skip_ids[i].ino == ino) return true;
  }
  return false;
}

static int cmp_wt_file_id(const void *a, const void *b) {
  const tmt_wt_file_id *fa = (const tmt_wt_file_id *)a;
  const tmt_wt_file_id *fb = (const tmt_wt_file_id *)b;
  if (fa->dev < fb->dev) return -1;
  if (fa->dev > fb->dev) return 1;
  if (fa->ino < fb->ino) return -1;
  if (fa->ino > fb->ino) return 1;
  return 0;
}

static bool wt_id_existed_before(const tmt_wt_snapshot *before, bool has_id, uint64_t dev, uint64_t ino) {
  if (!before || !has_id || !before->file_ids || before->file_id_count == 0) return false;
  tmt_wt_file_id key;
  key.dev = dev;
  key.ino = ino;
  return bsearch(&key, before->file_ids, before->file_id_count,
                 sizeof(tmt_wt_file_id), cmp_wt_file_id) != NULL;
}

static bool wt_entry_push(tmt_wt_snapshot *snap, const char *rel, bool is_dir,
                          uint64_t size, int64_t mtime_sec, int64_t mtime_nsec,
                          bool has_id, uint64_t dev, uint64_t ino) {
  if (snap->count >= TMT_WT_MAX_ENTRIES) {
    snap->truncated = true;
    return false;
  }
  if (snap->count >= snap->cap) {
    size_t ncap = snap->cap ? snap->cap * 2 : 256;
    if (ncap > TMT_WT_MAX_ENTRIES) ncap = TMT_WT_MAX_ENTRIES;
    tmt_wt_entry *ne = (tmt_wt_entry *)realloc(snap->entries, ncap * sizeof(tmt_wt_entry));
    if (!ne) {
      snap->truncated = true;
      return false;
    }
    snap->entries = ne;
    snap->cap = ncap;
  }
  size_t rlen = strlen(rel);
  char *dup = (char *)malloc(rlen + 1);
  if (!dup) {
    snap->truncated = true;
    return false;
  }
  memcpy(dup, rel, rlen + 1);
  tmt_wt_entry *e = &snap->entries[snap->count++];
  e->rel_path = dup;
  e->is_dir = is_dir;
  e->size = size;
  e->mtime_sec = mtime_sec;
  e->mtime_nsec = mtime_nsec;
  e->has_id = has_id;
  e->dev = dev;
  e->ino = ino;
  return true;
}

static void wt_scan_dir(tmt_wt_snapshot *snap, const tmt_wt_snapshot *filter_cfg,
                        const char *abs_dir, const char *rel_prefix, int depth) {
  if (snap->truncated) return;
  if (depth > TMT_WT_MAX_DEPTH) {
    snap->truncated = true;
    return;
  }
#ifdef _WIN32
  char pat[TMT_MAX_PATH];
  int pn = snprintf(pat, sizeof(pat), "%s\\*", abs_dir);
  if (pn < 0 || (size_t)pn >= sizeof(pat)) { snap->truncated = true; return; }
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) { snap->truncated = true; return; }
  do {
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
    bool is_reparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    bool is_dir = !is_reparse && ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    if (is_dir && wt_skip_dir(fd.cFileName, depth)) continue;
    char child_abs[TMT_MAX_PATH], child_rel[TMT_MAX_PATH];
    int ca = snprintf(child_abs, sizeof(child_abs), "%s\\%s", abs_dir, fd.cFileName);
    int cr = rel_prefix[0]
      ? snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_prefix, fd.cFileName)
      : snprintf(child_rel, sizeof(child_rel), "%s", fd.cFileName);
    if (ca < 0 || (size_t)ca >= sizeof(child_abs) || cr < 0 || (size_t)cr >= sizeof(child_rel)) {
      snap->truncated = true;
      continue;
    }
    if (is_dir && filter_cfg && filter_cfg->skip_dir_rel[0] &&
        wt_path_eq(filter_cfg->skip_dir_rel, child_rel)) continue;
    uint64_t dev = 0, ino = 0;
    bool has_id = false;
    if (!is_dir) {
      if (wt_is_skipped_rel(filter_cfg, child_rel)) continue;
      has_id = wt_get_file_id_path(child_abs, &dev, &ino);
      if (!has_id) { snap->truncated = true; continue; }
      if (wt_is_skipped_id(filter_cfg, has_id, dev, ino)) continue;
    }
    uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
    uint64_t ft = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fd.ftLastWriteTime.dwLowDateTime;
    if (!wt_entry_push(snap, child_rel, is_dir, sz, (int64_t)ft, 0, has_id, dev, ino)) break;
    if (is_dir) {
      wt_scan_dir(snap, filter_cfg, child_abs, child_rel, depth + 1);
    }
  } while (!snap->truncated && FindNextFileA(h, &fd));
  if (!snap->truncated && GetLastError() != ERROR_NO_MORE_FILES) {
    snap->truncated = true;
  }
  FindClose(h);
#else
  DIR *d = opendir(abs_dir);
  if (!d) { snap->truncated = true; return; }
  for (;;) {
    if (snap->truncated) break;
    errno = 0;
    struct dirent *ent = readdir(d);
    if (!ent) {
      if (errno != 0) snap->truncated = true;
      break;
    }
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    char child_abs[TMT_MAX_PATH], child_rel[TMT_MAX_PATH];
    int ca = snprintf(child_abs, sizeof(child_abs), "%s/%s", abs_dir, ent->d_name);
    int cr = rel_prefix[0]
      ? snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_prefix, ent->d_name)
      : snprintf(child_rel, sizeof(child_rel), "%s", ent->d_name);
    if (ca < 0 || (size_t)ca >= sizeof(child_abs) || cr < 0 || (size_t)cr >= sizeof(child_rel)) {
      snap->truncated = true;
      continue;
    }
    struct stat st;
    if (lstat(child_abs, &st) != 0) {
      snap->truncated = true;
      continue;
    }
    bool is_dir = S_ISDIR(st.st_mode);
    if (is_dir && wt_skip_dir(ent->d_name, depth)) continue;
    if (is_dir && filter_cfg && filter_cfg->skip_dir_rel[0] &&
        wt_path_eq(filter_cfg->skip_dir_rel, child_rel)) continue;
    uint64_t dev = (uint64_t)st.st_dev;
    uint64_t ino = (uint64_t)st.st_ino;
    if (!is_dir) {
      if (wt_is_skipped_rel(filter_cfg, child_rel)) continue;
      if (wt_is_skipped_id(filter_cfg, true, dev, ino)) continue;
    }
    int64_t msec = (int64_t)st.st_mtime;
    int64_t mnsec = 0;
#if defined(__APPLE__)
    msec = (int64_t)st.st_mtimespec.tv_sec;
    mnsec = (int64_t)st.st_mtimespec.tv_nsec;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
    msec = (int64_t)st.st_mtim.tv_sec;
    mnsec = (int64_t)st.st_mtim.tv_nsec;
#endif
    if (!wt_entry_push(snap, child_rel, is_dir, (uint64_t)st.st_size, msec, mnsec, true, dev, ino)) break;
    if (is_dir) {
      wt_scan_dir(snap, filter_cfg, child_abs, child_rel, depth + 1);
    }
  }
  closedir(d);
#endif
}

static int cmp_wt_entry(const void *a, const void *b) {
  const tmt_wt_entry *ea = (const tmt_wt_entry *)a;
  const tmt_wt_entry *eb = (const tmt_wt_entry *)b;
  return strcmp(ea->rel_path, eb->rel_path);
}

static int cmp_str_len_desc(const void *a, const void *b) {
  const char *sa = *(const char *const *)a;
  const char *sb = *(const char *const *)b;
  size_t la = strlen(sa), lb = strlen(sb);
  if (la > lb) return -1;
  if (la < lb) return 1;
  return strcmp(sb, sa);
}

static bool wt_safe_remove_rel(const char *root, const char *rel_path, bool is_dir,
                               bool expect_id, uint64_t exp_dev, uint64_t exp_ino) {
  if (!root || !root[0] || !rel_path || !rel_path[0]) return false;
#ifdef _WIN32
  (void)expect_id; (void)exp_dev; (void)exp_ino;
  /* Walk components to reject any reparse point (symlink/junction) ancestor */
  char cur[TMT_MAX_PATH];
  int rn = snprintf(cur, sizeof(cur), "%s", root);
  if (rn < 0 || (size_t)rn >= sizeof(cur)) return false;
  char rel_copy[TMT_MAX_PATH];
  snprintf(rel_copy, sizeof(rel_copy), "%s", rel_path);
  char *p = rel_copy;
  while (*p) {
    char *slash = strchr(p, '/');
    bool last = (slash == NULL);
    if (slash) *slash = '\0';
    if (!p[0] || strcmp(p, ".") == 0 || strcmp(p, "..") == 0) return false;
    size_t cl = strlen(cur);
    int n = snprintf(cur + cl, sizeof(cur) - cl, "\\%s", p);
    if (n < 0 || cl + (size_t)n >= sizeof(cur)) return false;
    DWORD attr = GetFileAttributesA(cur);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (!last) {
      if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
    } else {
      if (is_dir) {
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
        return RemoveDirectoryA(cur) != 0;
      } else {
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return false;
        return DeleteFileA(cur) != 0;
      }
    }
    p = slash + 1;
  }
  return false;
#else
  int cur_fd = open(root, O_RDONLY | O_DIRECTORY);
  if (cur_fd < 0) return false;
  char rel_copy[TMT_MAX_PATH];
  snprintf(rel_copy, sizeof(rel_copy), "%s", rel_path);
  char *p = rel_copy;
  bool ok = false;
  while (*p) {
    char *slash = strchr(p, '/');
    if (slash) {
      *slash = '\0';
      if (!p[0] || strcmp(p, ".") == 0 || strcmp(p, "..") == 0) break;
      int next_fd = openat(cur_fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
      close(cur_fd);
      cur_fd = next_fd;
      if (cur_fd < 0) return false;
      p = slash + 1;
    } else {
      if (!p[0] || strcmp(p, ".") == 0 || strcmp(p, "..") == 0) break;
      struct stat st;
      if (fstatat(cur_fd, p, &st, AT_SYMLINK_NOFOLLOW) != 0) break;
      if (is_dir) {
        if (!S_ISDIR(st.st_mode)) break;
        ok = (unlinkat(cur_fd, p, AT_REMOVEDIR) == 0);
      } else {
        if (S_ISDIR(st.st_mode)) break;
        if (expect_id && ((uint64_t)st.st_dev != exp_dev || (uint64_t)st.st_ino != exp_ino)) break;
        ok = (unlinkat(cur_fd, p, 0) == 0);
      }
      break;
    }
  }
  if (cur_fd >= 0) close(cur_fd);
  return ok;
#endif
}

void tmt_wt_snapshot_capture(tmt_wt_snapshot *snap, const tmt_config *cfg, const char *scratch_dir) {
  if (!snap) return;
  memset(snap, 0, sizeof(*snap));
  if (!cfg || !cfg->work_root[0]) return;
  snprintf(snap->root, sizeof(snap->root), "%s", cfg->work_root);
  if (scratch_dir && scratch_dir[0]) {
    wt_normalize_rel_path(cfg->work_root, scratch_dir, snap->skip_dir_rel, sizeof(snap->skip_dir_rel));
  }
  if (cfg->checkpoint_path[0]) {
    wt_record_raw_skip(snap, cfg->checkpoint_path);
    wt_add_skip_path(snap, cfg->work_root, cfg->checkpoint_path);
    char tmp[TMT_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s.tmp", cfg->checkpoint_path);
    wt_record_raw_skip(snap, tmp);
    wt_add_skip_path(snap, cfg->work_root, tmp);
  }
  if (cfg->baseline_out[0]) {
    wt_record_raw_skip(snap, cfg->baseline_out);
    wt_add_skip_path(snap, cfg->work_root, cfg->baseline_out);
    char tmp[TMT_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s.lock", cfg->baseline_out);
    wt_record_raw_skip(snap, tmp);
    wt_add_skip_path(snap, cfg->work_root, tmp);
  }
#ifdef _WIN32
  DWORD std_handles[2] = {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
  for (int i = 0; i < 2; i++) {
    HANDLE h = GetStdHandle(std_handles[i]);
    if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_DISK) {
      BY_HANDLE_FILE_INFORMATION info;
      if (GetFileInformationByHandle(h, &info)) {
        uint64_t dev = (uint64_t)info.dwVolumeSerialNumber;
        uint64_t ino = ((uint64_t)info.nFileIndexHigh << 32) | (uint64_t)info.nFileIndexLow;
        wt_add_skip_id(snap, dev, ino);
      }
    }
  }
#else
  struct stat st_out, st_err;
  if (fstat(STDOUT_FILENO, &st_out) == 0 && S_ISREG(st_out.st_mode)) {
    wt_add_skip_id(snap, (uint64_t)st_out.st_dev, (uint64_t)st_out.st_ino);
  }
  if (fstat(STDERR_FILENO, &st_err) == 0 && S_ISREG(st_err.st_mode)) {
    wt_add_skip_id(snap, (uint64_t)st_err.st_dev, (uint64_t)st_err.st_ino);
  }
#endif
  wt_scan_dir(snap, snap, snap->root, "", 0);
  if (snap->count > 1) {
    qsort(snap->entries, snap->count, sizeof(tmt_wt_entry), cmp_wt_entry);
  }
  /* Build sorted index of pre-existing file IDs to protect renamed/moved existing files */
  size_t id_cnt = 0;
  for (size_t i = 0; i < snap->count; i++) {
    if (!snap->entries[i].is_dir && snap->entries[i].has_id) id_cnt++;
  }
  if (id_cnt > 0) {
    snap->file_ids = (tmt_wt_file_id *)malloc(id_cnt * sizeof(tmt_wt_file_id));
    if (snap->file_ids) {
      size_t k = 0;
      for (size_t i = 0; i < snap->count; i++) {
        if (!snap->entries[i].is_dir && snap->entries[i].has_id) {
          snap->file_ids[k].dev = snap->entries[i].dev;
          snap->file_ids[k].ino = snap->entries[i].ino;
          k++;
        }
      }
      snap->file_id_count = k;
      if (k > 1) qsort(snap->file_ids, k, sizeof(tmt_wt_file_id), cmp_wt_file_id);
    } else {
      snap->truncated = true;
    }
  }
  snap->active = true;
}

void tmt_wt_snapshot_free(tmt_wt_snapshot *snap) {
  if (!snap) return;
  for (size_t i = 0; i < snap->count; i++) {
    free(snap->entries[i].rel_path);
  }
  free(snap->entries);
  free(snap->file_ids);
  memset(snap, 0, sizeof(*snap));
}

static void wt_record_sample(tmt_wt_diff_report *out, const char *rel) {
  if (!out || !rel || !rel[0] || out->sample_count >= 20) return;
  snprintf(out->sample_paths[out->sample_count++], TMT_MAX_PATH, "%s", rel);
}

void tmt_wt_snapshot_reconcile(const tmt_wt_snapshot *before, bool clean_created,
                               tmt_wt_diff_report *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  if (!before || !before->active || !before->root[0]) return;
  out->snapshot_truncated = before->truncated;

  /* Refresh tool-output skip paths/IDs now that checkpoint/baseline files may exist on disk */
  tmt_wt_snapshot eff_filter;
  memset(&eff_filter, 0, sizeof(eff_filter));
  snprintf(eff_filter.root, sizeof(eff_filter.root), "%s", before->root);
  snprintf(eff_filter.skip_dir_rel, sizeof(eff_filter.skip_dir_rel), "%s", before->skip_dir_rel);
  eff_filter.skip_path_count = before->skip_path_count;
  memcpy(eff_filter.skip_paths, before->skip_paths, sizeof(eff_filter.skip_paths));
  eff_filter.skip_id_count = before->skip_id_count;
  memcpy(eff_filter.skip_ids, before->skip_ids, sizeof(eff_filter.skip_ids));
  for (size_t i = 0; i < before->raw_skip_count; i++) {
    wt_add_skip_path(&eff_filter, before->root, before->raw_skip_paths[i]);
  }

  tmt_wt_snapshot after;
  memset(&after, 0, sizeof(after));
  snprintf(after.root, sizeof(after.root), "%s", before->root);
  wt_scan_dir(&after, &eff_filter, after.root, "", 0);
  if (after.truncated) out->snapshot_truncated = true;

  /* Only allow automatic deletion when BOTH snapshots are complete and error-free */
  bool allow_clean = clean_created && !before->truncated && !after.truncated;
  path_vec clean_parent_dirs = {0};

  for (size_t i = 0; i < after.count; i++) {
    const tmt_wt_entry *cur = &after.entries[i];
    tmt_wt_entry key;
    memset(&key, 0, sizeof(key));
    key.rel_path = cur->rel_path;
    const tmt_wt_entry *prev = (before->count > 0)
      ? (const tmt_wt_entry *)bsearch(&key, before->entries, before->count,
                                      sizeof(tmt_wt_entry), cmp_wt_entry)
      : NULL;
    if (!prev) {
      if (before->truncated) {
        /* Initial snapshot was incomplete; cannot safely claim unseen paths were created */
        continue;
      }
      if (cur->is_dir) {
        /* Never delete arbitrary empty directories; only remove newly created parents of cleaned files */
        continue;
      } else if (wt_id_existed_before(before, cur->has_id, cur->dev, cur->ino)) {
        /* Pre-existing file renamed/moved during campaign: NEVER delete, report as modified */
        out->modified_count++;
        wt_record_sample(out, cur->rel_path);
      } else {
        out->created_count++;
        bool removed = false;
        if (allow_clean) {
          removed = wt_safe_remove_rel(before->root, cur->rel_path, false,
                                       cur->has_id, cur->dev, cur->ino);
        }
        if (removed) {
          out->cleaned_files++;
          /* Record newly created ancestor directories of this cleaned file */
          char pbuf[TMT_MAX_PATH];
          snprintf(pbuf, sizeof(pbuf), "%s", cur->rel_path);
          for (;;) {
            char *sl = strrchr(pbuf, '/');
            if (!sl) break;
            *sl = '\0';
            if (!pbuf[0]) break;
            tmt_wt_entry dkey;
            memset(&dkey, 0, sizeof(dkey));
            dkey.rel_path = pbuf;
            bool existed = (before->count > 0) &&
              (bsearch(&dkey, before->entries, before->count, sizeof(tmt_wt_entry), cmp_wt_entry) != NULL);
            if (existed) break;
            bool dup = false;
            for (size_t di = 0; di < clean_parent_dirs.count; di++) {
              if (strcmp(clean_parent_dirs.items[di], pbuf) == 0) { dup = true; break; }
            }
            if (!dup) path_vec_push(&clean_parent_dirs, pbuf);
          }
        } else {
          out->remaining_created++;
          wt_record_sample(out, cur->rel_path);
        }
      }
    } else if (cur->is_dir != prev->is_dir) {
      /* File <-> directory type replacement: report as modified, never delete */
      out->modified_count++;
      wt_record_sample(out, cur->rel_path);
    } else if (!cur->is_dir && !prev->is_dir) {
      if (cur->size != prev->size ||
          cur->mtime_sec != prev->mtime_sec ||
          cur->mtime_nsec != prev->mtime_nsec) {
        out->modified_count++;
        wt_record_sample(out, cur->rel_path);
      }
    }
  }

  if (allow_clean && clean_parent_dirs.count > 0) {
    if (clean_parent_dirs.count > 1) {
      qsort(clean_parent_dirs.items, clean_parent_dirs.count, sizeof(char *), cmp_str_len_desc);
    }
    for (size_t i = 0; i < clean_parent_dirs.count; i++) {
      if (wt_safe_remove_rel(before->root, clean_parent_dirs.items[i], true, false, 0, 0)) {
        out->cleaned_dirs++;
      }
      free(clean_parent_dirs.items[i]);
    }
  } else {
    for (size_t i = 0; i < clean_parent_dirs.count; i++) free(clean_parent_dirs.items[i]);
  }
  free(clean_parent_dirs.items);
  tmt_wt_snapshot_free(&after);
}

void tmt_wt_emit_diagnostics(const tmt_wt_diff_report *diff, bool clean_created,
                             bool quiet, FILE *err_out) {
  if (!diff || !err_out) return;
  if (diff->snapshot_truncated) {
    if (clean_created) {
      fprintf(err_out,
              "warning: working-tree snapshot was incomplete (limit %d entries or scan error); skipping --clean-created for safety\n",
              TMT_WT_MAX_ENTRIES);
    } else {
      fprintf(err_out,
              "warning: working-tree snapshot was incomplete (limit %d entries or scan error); created-file detection skipped\n",
              TMT_WT_MAX_ENTRIES);
    }
  }
  if (diff->cleaned_files > 0 && !quiet) {
    if (diff->cleaned_dirs > 0) {
      fprintf(err_out,
              "note: cleaned %zu newly created working-tree file(s) and %zu empty directory(ies) (--clean-created)\n",
              diff->cleaned_files, diff->cleaned_dirs);
    } else {
      fprintf(err_out,
              "note: cleaned %zu newly created working-tree file(s) (--clean-created)\n",
              diff->cleaned_files);
    }
  }
  size_t remaining_total = diff->remaining_created + diff->modified_count;
  if (remaining_total > 0) {
    const char *verb = (diff->remaining_created > 0 && diff->modified_count > 0)
      ? "created or modified"
      : (diff->remaining_created > 0 ? "created" : "modified");
    fprintf(err_out, "warning: tests (or another process) %s %zu working-tree file(s) during campaign: ",
            verb, remaining_total);
    size_t show = diff->sample_count < 5 ? diff->sample_count : 5;
    for (size_t i = 0; i < show; i++) {
      if (i > 0) fprintf(err_out, ", ");
      fprintf(err_out, "%s", diff->sample_paths[i]);
    }
    if (remaining_total > show) {
      fprintf(err_out, " (+%zu more)", remaining_total - show);
    }
    if (diff->remaining_created > 0 && !clean_created) {
      fprintf(err_out, " (pass --clean-created to remove newly created files automatically)");
    }
    fprintf(err_out, "\n");
  }
}

void tmt_format_duration_eta(double sec, char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (!isfinite(sec) || sec < 0.0) sec = 0.0;
  if (sec > 3.6e12) sec = 3.6e12;
  if (sec < 59.95) {
    snprintf(out, cap, "%.1fs", sec);
  } else if (sec < 3599.5) {
    int total_sec = (int)(sec + 0.5);
    int mins = total_sec / 60;
    int rem = total_sec % 60;
    snprintf(out, cap, "%dm%02ds", mins, rem);
  } else {
    unsigned long long total_mins = (unsigned long long)(sec / 60.0 + 0.5);
    unsigned long long hrs = total_mins / 60ULL;
    unsigned long long mins = total_mins % 60ULL;
    snprintf(out, cap, "%lluh%02llum", hrs, mins);
  }
}

void tmt_format_eta_label(double min_sec, double max_sec, char *out, size_t cap) {
  if (!out || cap == 0) return;
  char a[64] = "";
  char b[64] = "";
  tmt_format_duration_eta(min_sec, a, sizeof(a));
  tmt_format_duration_eta(max_sec, b, sizeof(b));
  if (strcmp(a, b) == 0) {
    snprintf(out, cap, "~%s", a);
  } else {
    snprintf(out, cap, "~%s..%s", a, b);
  }
}

bool tmt_estimate_initial_eta_range(size_t proof_trials,
                                    size_t l2_only_trials,
                                    double total_proof_work_sec,
                                    double max_proof_trial_sec,
                                    bool has_fstar_baseline,
                                    double l2_base_sec,
                                    bool has_l2_baseline,
                                    uint32_t workers,
                                    double *min_est_sec_out,
                                    double *max_est_sec_out) {
  if (!min_est_sec_out || !max_est_sec_out) return false;
  size_t total_trials = proof_trials + l2_only_trials;
  if (total_trials == 0) return false;
  if (proof_trials > 0 &&
      (!has_fstar_baseline || !isfinite(total_proof_work_sec) || !isfinite(max_proof_trial_sec))) {
    return false;
  }
  if (l2_only_trials > 0 && (!has_l2_baseline || !isfinite(l2_base_sec))) return false;
  if (has_l2_baseline && !isfinite(l2_base_sec)) return false;

  uint32_t eff_workers = workers > 0 ? workers : 1;
  if ((size_t)eff_workers > total_trials) eff_workers = (uint32_t)total_trials;
  size_t batches = (total_trials + (size_t)eff_workers - 1) / (size_t)eff_workers;

  double l2_sec = (has_l2_baseline && l2_base_sec > 0.0) ? l2_base_sec : 0.0;
  double p_work = (proof_trials > 0 && total_proof_work_sec > 0.0) ? total_proof_work_sec : 0.0;
  double p_max = (proof_trials > 0 && max_proof_trial_sec > 0.0) ? max_proof_trial_sec : 0.0;

  double min_work = p_work + (double)l2_only_trials * l2_sec;
  double min_single_max = p_max;
  if (l2_only_trials > 0 && l2_sec > min_single_max) min_single_max = l2_sec;
  double min_est = (min_work / (double)total_trials) * (double)batches;
  if (min_est < min_single_max) min_est = min_single_max;

  double max_work = min_work + ((proof_trials > 0 && has_l2_baseline) ? (double)proof_trials * l2_sec : 0.0);
  double max_single_max = (proof_trials > 0 && has_l2_baseline) ? (p_max + l2_sec) : p_max;
  if (l2_only_trials > 0 && l2_sec > max_single_max) max_single_max = l2_sec;
  double max_est = (max_work / (double)total_trials) * (double)batches;
  if (max_est < max_single_max) max_est = max_single_max;

  *min_est_sec_out = min_est;
  *max_est_sec_out = max_est;
  return true;
}

static size_t normalize_line_match_path(const char *in, char *out, size_t cap, bool *anchored_dot_slash) {
  if (anchored_dot_slash) *anchored_dot_slash = false;
  if (!in || !in[0] || !out || cap == 0) return 0;
  size_t n = 0;
  const char *p = in;
  while (*p) {
    if (n + 1 >= cap) return 0; /* Reject overlong path rather than silently truncating */
#ifdef _WIN32
    out[n++] = (*p == '\\') ? '/' : *p;
#else
    out[n++] = *p;
#endif
    p++;
  }
  out[n] = '\0';
  size_t start = 0;
  while (out[start] == '.' && out[start + 1] == '/') {
    if (anchored_dot_slash) *anchored_dot_slash = true;
    start += 2;
    while (out[start] == '/') start++;
  }
  if (start > 0) {
    size_t rem = n - start;
    memmove(out, out + start, rem + 1);
    n = rem;
  }
  return n;
}

bool tmt_line_file_matches(const char *candidate_path, const char *filter_file) {
  char cand_norm[TMT_MAX_PATH];
  char filt_norm[TMT_MAX_PATH];
  bool filt_anchored = false;
  size_t clen = normalize_line_match_path(candidate_path, cand_norm, sizeof(cand_norm), NULL);
  size_t flen = normalize_line_match_path(filter_file, filt_norm, sizeof(filt_norm), &filt_anchored);
  if (clen == 0 || flen == 0) return false;
  if (strcmp(cand_norm, filt_norm) == 0) return true;
  if (!filt_anchored && clen > flen && cand_norm[clen - flen - 1] == '/' &&
      strcmp(cand_norm + clen - flen, filt_norm) == 0) {
    return true;
  }
  return false;
}
