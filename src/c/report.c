#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#include <sys/file.h>
#endif

void tmt_json_escape(FILE *out, const char *s) {
  fputc('"', out);
  const unsigned char *p = (const unsigned char *)s;
  while (p && *p) {
    unsigned char c = *p;
    if (c < 0x80) {
      switch (c) {
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
          if (c < 0x20) fprintf(out, "\\u%04x", c);
          else fputc(c, out);
      }
      p++;
    } else if (c >= 0xC2 && c <= 0xDF && (p[1] & 0xC0) == 0x80) {
      fputc(p[0], out); fputc(p[1], out);
      p += 2;
    } else if (c >= 0xE0 && c <= 0xEF &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
               !(c == 0xE0 && p[1] < 0xA0) && !(c == 0xED && p[1] >= 0xA0)) {
      fputc(p[0], out); fputc(p[1], out); fputc(p[2], out);
      p += 3;
    } else if (c >= 0xF0 && c <= 0xF4 &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80 &&
               !(c == 0xF0 && p[1] < 0x90) && !(c == 0xF4 && p[1] >= 0x90)) {
      fputc(p[0], out); fputc(p[1], out); fputc(p[2], out); fputc(p[3], out);
      p += 4;
    } else {
      fputs("\\ufffd", out);
      p++;
    }
  }
  fputc('"', out);
}

static void json_escape(FILE *out, const char *s) {
  tmt_json_escape(out, s);
}

static bool is_gap_verdict(uint8_t v) {
  return v == 2 || v == 3 || v == 4 || v == 5;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

static bool parse_hex4(const char *p, uint32_t *out) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    int d = hex_val(p[i]);
    if (d < 0) return false;
    v = (v << 4) | (uint32_t)d;
  }
  *out = v;
  return true;
}

static bool append_byte(char **buf, size_t *len, size_t *cap, char b) {
  if (!buf) return true;
  if (*len + 2 > *cap) {
    size_t ncap = (*cap == 0) ? 64 : (*cap * 2);
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
  }
  (*buf)[(*len)++] = b;
  (*buf)[*len] = '\0';
  return true;
}

static bool append_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
  if (cp <= 0x7F) {
    return append_byte(buf, len, cap, (char)cp);
  } else if (cp <= 0x7FF) {
    return append_byte(buf, len, cap, (char)(0xC0 | (cp >> 6))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    return append_byte(buf, len, cap, (char)(0xE0 | (cp >> 12))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 6) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    return append_byte(buf, len, cap, (char)(0xF0 | (cp >> 18))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 12) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 6) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  }
  return true;
}

static bool read_json_quoted_alloc(const char **pp, char **out_str) {
  const char *p = *pp;
  if (*p != '"') return false;
  p++;
  char *buf = NULL;
  size_t len = 0, cap = 0;
  if (out_str) {
    buf = (char *)malloc(64);
    if (!buf) return false;
    buf[0] = '\0';
    cap = 64;
  }
  while (*p && *p != '"') {
    char ch = *p++;
    if (ch == '\\' && *p) {
      char esc = *p++;
      if (esc == 'u') {
        uint32_t u1 = 0;
        if (p[0] && p[1] && p[2] && p[3] && parse_hex4(p, &u1)) {
          p += 4;
          if (u1 >= 0xD800 && u1 <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
            uint32_t u2 = 0;
            if (p[2] && p[3] && p[4] && p[5] && parse_hex4(p + 2, &u2) &&
                u2 >= 0xDC00 && u2 <= 0xDFFF) {
              p += 6;
              u1 = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
            }
          }
          if (out_str && !append_utf8(&buf, &len, &cap, u1)) { free(buf); return false; }
          continue;
        }
      }
      switch (esc) {
        case '"':  ch = '"'; break;
        case '\\': ch = '\\'; break;
        case '/':  ch = '/'; break;
        case 'b':  ch = '\b'; break;
        case 'f':  ch = '\f'; break;
        case 'n':  ch = '\n'; break;
        case 'r':  ch = '\r'; break;
        case 't':  ch = '\t'; break;
        default:   ch = esc; break;
      }
    }
    if (out_str && !append_byte(&buf, &len, &cap, ch)) { free(buf); return false; }
  }
  if (*p == '"') p++;
  *pp = p;
  if (out_str) *out_str = buf;
  return true;
}

static char *dup_str(const char *s) {
  size_t n = s ? strlen(s) : 0;
  char *d = (char *)malloc(n + 1);
  if (!d) return NULL;
  if (n > 0) memcpy(d, s, n);
  d[n] = '\0';
  return d;
}

void tmt_baseline_free(tmt_baseline_entry *entries, size_t count) {
  if (!entries) return;
  for (size_t i = 0; i < count; i++) {
    free(entries[i].reason);
    entries[i].reason = NULL;
  }
}

static bool baseline_entries_same_identity(const tmt_baseline_entry *a,
                                           const char *file, uint32_t line,
                                           const char *rule, const char *orig, const char *repl,
                                           const char *enclosing_fn, const char *norm_src,
                                           const char *src_hash, bool malformed) {
  if (a->malformed != malformed) return false;
  if (strcmp(a->file, file ? file : "") != 0) return false;
  if (a->line != line) return false;
  if (strcmp(a->rule, rule ? rule : "") != 0) return false;
  if (strcmp(a->original, orig ? orig : "") != 0) return false;
  if (strcmp(a->replacement, repl ? repl : "") != 0) return false;
  if (strcmp(a->enclosing_fn, enclosing_fn ? enclosing_fn : "") != 0) return false;
  if (strcmp(a->source_line, norm_src ? norm_src : "") != 0) return false;
  if (strcmp(a->source_line_hash, src_hash ? src_hash : "") != 0) return false;
  return true;
}

static bool add_baseline_entry(tmt_baseline_entry *entries, size_t *count, size_t max_entries,
                               const char *id, const char *file, uint32_t line,
                               const char *rule, const char *orig, const char *repl,
                               const char *enclosing_fn, const char *source_line,
                               const char *source_line_hash, bool malformed,
                               const char *reason) {
  if (!id || !id[0]) return true;
  char norm_src[160] = "";
  if (source_line && source_line[0]) {
    tmt_normalize_source_context(source_line, norm_src, sizeof(norm_src));
  }
  for (size_t i = 0; i < *count; i++) {
    if (strcmp(entries[i].id, id) == 0 &&
        baseline_entries_same_identity(&entries[i], file, line, rule, orig, repl,
                                       enclosing_fn, norm_src, source_line_hash, malformed)) {
      if (reason && reason[0] && (!entries[i].reason || !entries[i].reason[0])) {
        free(entries[i].reason);
        entries[i].reason = dup_str(reason);
      }
      return true;
    }
  }
  if (*count >= max_entries) return false;
  tmt_baseline_entry *e = &entries[*count];
  memset(e, 0, sizeof(*e));
  snprintf(e->id, sizeof(e->id), "%s", id);
  if (file && file[0]) snprintf(e->file, sizeof(e->file), "%s", file);
  e->line = line;
  if (rule && rule[0]) snprintf(e->rule, sizeof(e->rule), "%s", rule);
  if (orig && orig[0]) snprintf(e->original, sizeof(e->original), "%s", orig);
  if (repl && repl[0]) snprintf(e->replacement, sizeof(e->replacement), "%s", repl);
  if (enclosing_fn && enclosing_fn[0]) snprintf(e->enclosing_fn, sizeof(e->enclosing_fn), "%s", enclosing_fn);
  if (norm_src[0]) snprintf(e->source_line, sizeof(e->source_line), "%s", norm_src);
  if (source_line_hash && source_line_hash[0]) {
    snprintf(e->source_line_hash, sizeof(e->source_line_hash), "%s", source_line_hash);
  }
  e->malformed = malformed;
  e->reason = dup_str(reason ? reason : "");
  (*count)++;
  return true;
}

static bool read_json_quoted_strict(const char **pp, char *out, size_t cap, bool reject_truncation);

static bool is_hex16(const char *s) {
  if (!s || strlen(s) != 16) return false;
  for (size_t i = 0; i < 16; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

static bool read_baseline_string_field(const char **pp, char *dst, size_t dst_cap, bool *malformed) {
  if (!read_json_quoted_strict(pp, dst, dst_cap, true)) {
    *malformed = true;
    dst[0] = '\0';
    return false;
  }
  return true;
}

static bool baseline_load_internal(const char *path, tmt_baseline_entry *entries, size_t *count,
                                   size_t max_entries, bool *truncated_array_out) {
  *count = 0;
  if (truncated_array_out) *truncated_array_out = false;
  size_t len = 0;
  char *data = tmt_read_file(path, &len);
  if (!data) return false;
  if (memchr(data, '\0', len) != NULL) {
    free(data);
    return false;
  }

  const char *p = data;
  bool in_array = false;
  bool arr_closed = false;
  /* Locate the findings or ids array if present, else scan full document */
  const char *arr = strstr(data, "\"findings\"");
  if (!arr) arr = strstr(data, "\"ids\"");
  if (arr) {
    const char *lb = strchr(arr, '[');
    if (lb) {
      p = lb + 1;
      in_array = true;
    }
  }

  while (*p && *count < max_entries) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
    if (!*p) break;
    if (*p == ']') {
      arr_closed = true;
      break;
    }
    if (*p == '"') {
      /* Legacy string entry: "tmt-..." */
      char id[128] = "";
      if (read_json_quoted_strict(&p, id, sizeof(id), true) && strncmp(id, "tmt-", 4) == 0) {
        add_baseline_entry(entries, count, max_entries, id, "", 0, "", "", "", "", "", "", false, "");
      } else {
        if (*p) p++;
      }
    } else if (*p == '{') {
      /* Structured object entry: {"id": "tmt-...", ..., "reason": "..."} */
      p++;
      char id[128] = "";
      char file[TMT_MAX_PATH] = "";
      uint32_t line_no = 0;
      char rule[64] = "";
      char orig[64] = "";
      char repl[64] = "";
      char enclosing_fn[128] = "";
      char source_line[160] = "";
      char source_line_hash[17] = "";
      bool malformed = false;
      char *reason = NULL;
      int depth = 1;
      while (*p && depth > 0) {
        if (*p == '"') {
          char key[64] = "";
          if (!read_json_quoted_strict(&p, key, sizeof(key), false)) {
            malformed = true;
            break;
          }
          const char *q = p;
          while (*q && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
          if (*q == ':') {
            q++;
            while (*q && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
            if (depth == 1) {
              bool is_str_field = (strcmp(key, "id") == 0 || strcmp(key, "file") == 0 ||
                                   strcmp(key, "rule") == 0 || strcmp(key, "original") == 0 ||
                                   strcmp(key, "replacement") == 0 || strcmp(key, "enclosingFn") == 0 ||
                                   strcmp(key, "sourceLine") == 0 || strcmp(key, "sourceLineHash") == 0 ||
                                   strcmp(key, "reason") == 0);
              if (is_str_field) {
                if (*q != '"') {
                  malformed = true;
                  p = q;
                  continue;
                }
                p = q;
                if (strcmp(key, "id") == 0) {
                  read_baseline_string_field(&p, id, sizeof(id), &malformed);
                } else if (strcmp(key, "file") == 0) {
                  read_baseline_string_field(&p, file, sizeof(file), &malformed);
                } else if (strcmp(key, "rule") == 0) {
                  read_baseline_string_field(&p, rule, sizeof(rule), &malformed);
                } else if (strcmp(key, "original") == 0) {
                  read_baseline_string_field(&p, orig, sizeof(orig), &malformed);
                } else if (strcmp(key, "replacement") == 0) {
                  read_baseline_string_field(&p, repl, sizeof(repl), &malformed);
                } else if (strcmp(key, "enclosingFn") == 0) {
                  read_baseline_string_field(&p, enclosing_fn, sizeof(enclosing_fn), &malformed);
                } else if (strcmp(key, "sourceLine") == 0) {
                  read_baseline_string_field(&p, source_line, sizeof(source_line), &malformed);
                } else if (strcmp(key, "sourceLineHash") == 0) {
                  if (read_baseline_string_field(&p, source_line_hash, sizeof(source_line_hash), &malformed) &&
                      source_line_hash[0] && !is_hex16(source_line_hash)) {
                    malformed = true;
                  }
                } else if (strcmp(key, "reason") == 0) {
                  free(reason);
                  reason = NULL;
                  if (!read_json_quoted_alloc(&p, &reason)) malformed = true;
                }
                continue;
              } else if (strcmp(key, "line") == 0) {
                if (*q >= '0' && *q <= '9') {
                  errno = 0;
                  char *endp = NULL;
                  unsigned long long v = strtoull(q, &endp, 10);
                  if (errno == ERANGE || !endp || v > 4294967295ULL ||
                      (*endp != ',' && *endp != '}' && *endp != ' ' && *endp != '\t' && *endp != '\r' && *endp != '\n')) {
                    malformed = true;
                  } else {
                    line_no = (uint32_t)v;
                  }
                  p = endp ? endp : q + 1;
                } else {
                  malformed = true;
                  p = q;
                }
                continue;
              } else if (*q == '"') {
                p = q;
                if (!read_json_quoted_strict(&p, NULL, 0, false)) {
                  malformed = true;
                  break;
                }
                continue;
              }
            }
          }
          continue;
        }
        if (*p == '{') depth++;
        else if (*p == '}') depth--;
        p++;
      }
      if (depth != 0) malformed = true;
      if (id[0] == 't' && strncmp(id, "tmt-", 4) == 0) {
        add_baseline_entry(entries, count, max_entries, id, file, line_no, rule, orig, repl,
                           enclosing_fn, source_line, source_line_hash, malformed, reason ? reason : "");
      }
      free(reason);
    } else {
      p++;
    }
  }
  if (in_array && !arr_closed) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
    if (*p == ']') {
      arr_closed = true;
    } else if (*count >= max_entries && (*p == '{' || *p == '"')) {
      /* Exceeded max_entries: fail closed rather than silently truncating or marking valid entries malformed */
      tmt_baseline_free(entries, *count);
      *count = 0;
      free(data);
      return false;
    }
  }
  if (in_array && !arr_closed) {
    if (truncated_array_out) *truncated_array_out = true;
    for (size_t i = 0; i < *count; i++) {
      entries[i].malformed = true;
    }
  }
  free(data);
  return true;
}

bool tmt_baseline_load(const char *path, tmt_baseline_entry *entries, size_t *count, size_t max_entries) {
  return baseline_load_internal(path, entries, count, max_entries, NULL);
}

static bool baseline_entry_matches_metadata(const tmt_baseline_entry *e, const tmt_mutant *m,
                                            char *mismatch_detail, size_t detail_cap) {
  if (!e || !m) return false;
  if (e->malformed) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "malformed baseline metadata");
    }
    return false;
  }
  if (e->file[0]) {
    const char *canon = m->canonical_file[0] ? m->canonical_file : m->file;
    if (strcmp(e->file, canon) != 0 && strcmp(e->file, m->file) != 0) {
      if (mismatch_detail && detail_cap > 0) {
        snprintf(mismatch_detail, detail_cap, "file mismatch (baseline '%s' vs current '%s')", e->file, canon);
      }
      return false;
    }
  }
  if (e->line > 0 && e->line != m->cand.edit.line) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "line mismatch (baseline %u vs current %u)", e->line, m->cand.edit.line);
    }
    return false;
  }
  if (e->rule[0]) {
    const char *cur_rule = tmt_rule_name(m->cand.rule_id);
    if (strcmp(e->rule, cur_rule) != 0) {
      if (mismatch_detail && detail_cap > 0) {
        snprintf(mismatch_detail, detail_cap, "rule mismatch (baseline '%s' vs current '%s')", e->rule, cur_rule);
      }
      return false;
    }
  }
  if (e->original[0] && strcmp(e->original, m->original_text) != 0) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "original mismatch (baseline '%s' vs current '%s')",
               e->original, m->original_text);
    }
    return false;
  }
  if (e->replacement[0] && strcmp(e->replacement, m->replacement_text) != 0) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "replacement mismatch (baseline '%s' vs current '%s')",
               e->replacement, m->replacement_text);
    }
    return false;
  }
  if (e->enclosing_fn[0] && strcmp(e->enclosing_fn, m->enclosing_fn) != 0) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "enclosingFn mismatch (baseline '%s' vs current '%s')",
               e->enclosing_fn, m->enclosing_fn[0] ? m->enclosing_fn : "<none>");
    }
    return false;
  }
  if (e->source_line_hash[0]) {
    if (!m->source_line_hash[0] || strcmp(e->source_line_hash, m->source_line_hash) != 0) {
      if (mismatch_detail && detail_cap > 0) {
        snprintf(mismatch_detail, detail_cap, "sourceLineHash mismatch (baseline '%s' vs current '%s')",
                 e->source_line_hash, m->source_line_hash[0] ? m->source_line_hash : "<none>");
      }
      return false;
    }
  } else if (e->source_line[0]) {
    if (!m->source_line[0]) {
      if (mismatch_detail && detail_cap > 0) {
        snprintf(mismatch_detail, detail_cap, "sourceLine mismatch (baseline present vs current <none>)");
      }
      return false;
    }
    char norm_entry[160];
    char norm_cur[160];
    tmt_normalize_source_context(e->source_line, norm_entry, sizeof(norm_entry));
    tmt_normalize_source_context(m->source_line, norm_cur, sizeof(norm_cur));
    if (strcmp(norm_entry, norm_cur) != 0) {
      if (mismatch_detail && detail_cap > 0) {
        snprintf(mismatch_detail, detail_cap, "sourceLine mismatch (baseline '%s' vs current '%s')",
                 norm_entry, norm_cur);
      }
      return false;
    }
  }
  return true;
}

tmt_baseline_match_status tmt_baseline_match_mutant(const tmt_baseline_entry *entries, size_t count,
                                                    const tmt_mutant *m,
                                                    char *mismatch_detail, size_t detail_cap) {
  if (mismatch_detail && detail_cap > 0) mismatch_detail[0] = '\0';
  if (!entries || count == 0 || !m || !m->finding_id[0]) return TMT_BASELINE_NO_MATCH;
  bool id_seen = false;
  char first_mismatch[256] = "";
  for (size_t i = 0; i < count; i++) {
    if (strcmp(entries[i].id, m->finding_id) != 0) continue;
    id_seen = true;
    char detail[256] = "";
    if (baseline_entry_matches_metadata(&entries[i], m, detail, sizeof(detail))) {
      return TMT_BASELINE_MATCH;
    }
    if (!first_mismatch[0] && detail[0]) {
      snprintf(first_mismatch, sizeof(first_mismatch), "%s", detail);
    }
  }
  if (id_seen) {
    if (mismatch_detail && detail_cap > 0) {
      snprintf(mismatch_detail, detail_cap, "%s",
               first_mismatch[0] ? first_mismatch : "metadata mismatch");
    }
    return TMT_BASELINE_MISMATCH;
  }
  return TMT_BASELINE_NO_MATCH;
}

static const char *lookup_baseline_reason(const tmt_baseline_entry *entries, size_t count,
                                          const tmt_mutant *m) {
  if (!entries || !m || !m->finding_id[0]) return "";
  for (size_t i = 0; i < count; i++) {
    if (strcmp(entries[i].id, m->finding_id) == 0 &&
        baseline_entry_matches_metadata(&entries[i], m, NULL, 0) &&
        entries[i].reason && entries[i].reason[0]) {
      return entries[i].reason;
    }
  }
  return "";
}

static bool results_contain_id(const tmt_result_list *results, const char *id) {
  if (!results || !id) return false;
  for (size_t i = 0; i < results->count; i++) {
    if (strcmp(results->items[i].mutant.finding_id, id) == 0) return true;
  }
  return false;
}

static void emit_baseline_entry_json(FILE *fp, const char *id, const char *file, uint32_t line,
                                     const char *rule, const char *orig, const char *repl,
                                     const char *enclosing_fn, const char *source_line,
                                     const char *source_line_hash,
                                     const char *reason) {
  fprintf(fp, "    {\"id\": ");
  json_escape(fp, id);
  fprintf(fp, ", \"file\": ");
  json_escape(fp, file ? file : "");
  fprintf(fp, ", \"line\": %u, \"rule\": ", line);
  json_escape(fp, rule ? rule : "");
  fprintf(fp, ", \"original\": ");
  json_escape(fp, orig ? orig : "");
  fprintf(fp, ", \"replacement\": ");
  json_escape(fp, repl ? repl : "");
  if (enclosing_fn && enclosing_fn[0]) {
    fprintf(fp, ", \"enclosingFn\": ");
    json_escape(fp, enclosing_fn);
  }
  if (source_line && source_line[0]) {
    char norm_src[160];
    tmt_normalize_source_context(source_line, norm_src, sizeof(norm_src));
    if (norm_src[0]) {
      fprintf(fp, ", \"sourceLine\": ");
      json_escape(fp, norm_src);
    }
  }
  if (source_line_hash && source_line_hash[0]) {
    fprintf(fp, ", \"sourceLineHash\": ");
    json_escape(fp, source_line_hash);
  }
  fprintf(fp, ", \"reason\": ");
  json_escape(fp, reason ? reason : "");
  fprintf(fp, "}");
}

static bool baseline_save_locked(const char *path, const tmt_result_list *results,
                              const tmt_baseline_entry *existing, size_t existing_count,
                              bool merge_out_of_scope, bool preserve_full_only_rules,
                              size_t *preserved_out, size_t *removed_out, const tmt_config *cfg) {
  if (preserved_out) *preserved_out = 0;
  if (removed_out) *removed_out = 0;

  /* Collect combined prior entries from --baseline and destination file on disk */
  const size_t max_baseline = 4096;
  tmt_baseline_entry *prior = (tmt_baseline_entry *)calloc(max_baseline, sizeof(tmt_baseline_entry));
  if (!prior) return false;
  size_t prior_count = 0;
  for (size_t i = 0; i < existing_count; i++) {
    if (!add_baseline_entry(prior, &prior_count, max_baseline,
                            existing[i].id, existing[i].file, existing[i].line,
                            existing[i].rule, existing[i].original, existing[i].replacement,
                            existing[i].enclosing_fn, existing[i].source_line,
                            existing[i].source_line_hash, existing[i].malformed,
                            existing[i].reason ? existing[i].reason : "")) {
      tmt_baseline_free(prior, prior_count);
      free(prior);
      return false;
    }
  }
  if (tmt_file_exists(path)) {
    tmt_baseline_entry *disk = (tmt_baseline_entry *)calloc(max_baseline, sizeof(tmt_baseline_entry));
    size_t disk_count = 0;
    bool disk_truncated = false;
    if (!disk) {
      tmt_baseline_free(prior, prior_count);
      free(prior);
      return false;
    }
    if (!baseline_load_internal(path, disk, &disk_count, max_baseline, &disk_truncated) || disk_truncated) {
      tmt_baseline_free(disk, disk_count);
      free(disk);
      tmt_baseline_free(prior, prior_count);
      free(prior);
      return false;
    }
    for (size_t i = 0; i < disk_count; i++) {
      if (!add_baseline_entry(prior, &prior_count, max_baseline,
                              disk[i].id, disk[i].file, disk[i].line,
                              disk[i].rule, disk[i].original, disk[i].replacement,
                              disk[i].enclosing_fn, disk[i].source_line,
                              disk[i].source_line_hash, disk[i].malformed,
                              disk[i].reason ? disk[i].reason : "")) {
        tmt_baseline_free(disk, disk_count);
        free(disk);
        tmt_baseline_free(prior, prior_count);
        free(prior);
        return false;
      }
    }
    tmt_baseline_free(disk, disk_count);
    free(disk);
  }

  char tmp_path[TMT_MAX_PATH];
  FILE *fp = NULL;
#ifdef _WIN32
  for (unsigned attempt = 0; attempt < 100; attempt++) {
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.%lu.%u.tmp", path, GetCurrentProcessId(), attempt);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) break;
    int fd = _open(tmp_path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_TEXT, _S_IREAD | _S_IWRITE);
    if (fd < 0 && errno == EEXIST) continue;
    if (fd >= 0 && !(fp = _fdopen(fd, "w"))) {
      _close(fd);
      remove(tmp_path);
    }
    break;
  }
#else
  int n = snprintf(tmp_path, sizeof(tmp_path), "%s.XXXXXX", path);
  if (n >= 0 && (size_t)n < sizeof(tmp_path)) {
    int fd = mkstemp(tmp_path);
    if (fd >= 0 && !(fp = fdopen(fd, "w"))) {
      close(fd);
      remove(tmp_path);
    }
  }
#endif
  if (!fp) {
    tmt_baseline_free(prior, prior_count);
    free(prior);
    return false;
  }
  fprintf(fp, "{\n  \"schemaVersion\": %d,\n  \"findings\": [\n", TMT_SCHEMA_VERSION);
  bool first = true;
  size_t written_count = 0;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated || !is_gap_verdict(r->verdict)) continue;
    if (++written_count > max_baseline) {
      fclose(fp);
      remove(tmp_path);
      tmt_baseline_free(prior, prior_count);
      free(prior);
      return false;
    }
    if (!first) fprintf(fp, ",\n");
    first = false;
    const char *reason = lookup_baseline_reason(prior, prior_count, &r->mutant);
    emit_baseline_entry_json(fp,
                             r->mutant.finding_id,
                             r->mutant.canonical_file[0] ? r->mutant.canonical_file : r->mutant.file,
                             r->mutant.cand.edit.line,
                             tmt_rule_name(r->mutant.cand.rule_id),
                             r->mutant.original_text,
                             r->mutant.replacement_text,
                             r->mutant.enclosing_fn,
                             r->mutant.source_line,
                             r->mutant.source_line_hash,
                             reason);
  }

  size_t preserved = 0, removed = 0;
  for (size_t i = 0; i < prior_count; i++) {
    if (prior[i].malformed) {
      removed++;
      continue;
    }
    bool in_results = results_contain_id(results, prior[i].id);
    if (!in_results) {
      if (merge_out_of_scope ||
          (preserve_full_only_rules &&
           (tmt_rule_is_full_only_name(prior[i].rule) ||
            (strcmp(prior[i].rule, "int-literal-threshold/v1") == 0 &&
             prior[i].original[0] && strspn(prior[i].original, "0123456789_") == strlen(prior[i].original))))) {
        if (++written_count > max_baseline) {
          fclose(fp);
          remove(tmp_path);
          tmt_baseline_free(prior, prior_count);
          free(prior);
          return false;
        }
        if (!first) fprintf(fp, ",\n");
        first = false;
        emit_baseline_entry_json(fp, prior[i].id, prior[i].file, prior[i].line,
                                 prior[i].rule, prior[i].original, prior[i].replacement,
                                 prior[i].enclosing_fn, prior[i].source_line,
                                 prior[i].source_line_hash,
                                 prior[i].reason ? prior[i].reason : "");
        preserved++;
      } else {
        removed++;
      }
    } else {
      /* Was evaluated in this run: preserve if still gap OR inconclusive (timeout/infra_error) */
      bool still_gap = false;
      bool inconclusive = false;
      for (size_t j = 0; j < results->count; j++) {
        if (strcmp(results->items[j].mutant.finding_id, prior[i].id) == 0) {
          if (is_gap_verdict(results->items[j].verdict) && !results->items[j].unevaluated) still_gap = true;
          else if (results->items[j].unevaluated || results->items[j].verdict == 7 || results->items[j].infra_error) inconclusive = true;
          break;
        }
      }
      if (!still_gap && inconclusive) {
        if (++written_count > max_baseline) {
          fclose(fp);
          remove(tmp_path);
          tmt_baseline_free(prior, prior_count);
          free(prior);
          return false;
        }
        if (!first) fprintf(fp, ",\n");
        first = false;
        emit_baseline_entry_json(fp, prior[i].id, prior[i].file, prior[i].line,
                                 prior[i].rule, prior[i].original, prior[i].replacement,
                                 prior[i].enclosing_fn, prior[i].source_line,
                                 prior[i].source_line_hash,
                                 prior[i].reason ? prior[i].reason : "");
        preserved++;
      } else if (!still_gap) {
        removed++;
      }
    }
  }

  fprintf(fp, "\n  ]\n}\n");
  bool closed_ok = !ferror(fp);
#ifndef _WIN32
  struct stat st;
  mode_t mode = 0;
  if (stat(path, &st) == 0) {
    mode = st.st_mode & 0777;
  } else if (errno == ENOENT) {
    /* Baseline publication runs after the workers have finished. */
    mode_t mask = umask(0777);
    umask(mask);
    mode = 0666 & ~mask;
  } else {
    closed_ok = false;
  }
  if (closed_ok && (fflush(fp) != 0 || fchmod(fileno(fp), mode) != 0)) closed_ok = false;
#endif
  if (fclose(fp) != 0) closed_ok = false;
  tmt_baseline_free(prior, prior_count);
  free(prior);
  if (!closed_ok || (cfg && !tmt_validate_output_paths(cfg, NULL, NULL, 0))) {
    remove(tmp_path);
    return false;
  }
#ifdef _WIN32
  bool replaced = MoveFileExA(tmp_path, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
  bool replaced = rename(tmp_path, path) == 0;
#endif
  if (!replaced) {
    remove(tmp_path);
    return false;
  }
  if (preserved_out) *preserved_out = preserved;
  if (removed_out) *removed_out = removed;
  return true;
}

/* Lock a stable sibling, never the inode that rename replaces. Unlinking the
   lock file could strand waiters on the old inode and allow two writers in. */
bool tmt_baseline_save_scoped(const char *path, const tmt_result_list *results,
                              const tmt_baseline_entry *existing, size_t existing_count,
                              bool merge_out_of_scope, bool preserve_full_only_rules,
                              size_t *preserved_out, size_t *removed_out, const tmt_config *cfg) {
  char lock_path[TMT_MAX_PATH];
  int n = snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
  if (n < 0 || (size_t)n >= sizeof(lock_path)) return false;
#ifdef _WIN32
  HANDLE lock = CreateFileA(lock_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (lock == INVALID_HANDLE_VALUE) return false;
  OVERLAPPED offset = {0};
  if (!LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset)) {
    CloseHandle(lock);
    return false;
  }
#else
  int lock = open(lock_path, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0666);
  if (lock < 0) return false;
  struct stat st;
  struct stat named;
  if (fstat(lock, &st) || !S_ISREG(st.st_mode) || flock(lock, LOCK_EX) ||
      lstat(lock_path, &named) || st.st_dev != named.st_dev || st.st_ino != named.st_ino) {
    close(lock);
    return false;
  }
#endif
  /* An in-place input was read before acquiring the lock. Merging it again
     could resurrect findings a previous writer has already removed. */
  if (cfg && cfg->baseline_in[0]) {
    char in[TMT_MAX_PATH], out[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg->work_root, cfg->baseline_in, in, sizeof(in));
    tmt_normalize_display_path(cfg->work_root, path, out, sizeof(out));
    if (!strcmp(in, out)) existing_count = 0;
  }
  bool ok = (!cfg || tmt_validate_output_paths(cfg, NULL, NULL, 0)) &&
            baseline_save_locked(path, results, existing, existing_count,
                                 merge_out_of_scope, preserve_full_only_rules,
                                 preserved_out, removed_out, cfg);
#ifdef _WIN32
  UnlockFileEx(lock, 0, 1, 0, &offset);
  CloseHandle(lock);
#else
  close(lock);
#endif
  return ok;
}

bool tmt_baseline_save_ex(const char *path, const tmt_result_list *results,
                          const tmt_baseline_entry *existing, size_t existing_count,
                          bool merge_out_of_scope,
                          size_t *preserved_out, size_t *removed_out) {
  return tmt_baseline_save_scoped(path, results, existing, existing_count,
                                  merge_out_of_scope, false,
                                  preserved_out, removed_out, NULL);
}

bool tmt_baseline_save(const char *path, const tmt_result_list *results,
                       const tmt_baseline_entry *existing, size_t existing_count) {
  return tmt_baseline_save_ex(path, results, existing, existing_count, false, NULL, NULL);
}

/* The longest record that tmt_checkpoint_append_ex writes is below 3 KiB. */
#define CHECKPOINT_LINE_MAX 4096

/* Keeps the intact records of expected_ctx, chosen by the same reader that loads them. */
bool tmt_checkpoint_reset_stale(const char *path, const char *expected_ctx, const tmt_config *cfg) {
  struct stat st;
  if (stat(path, &st) != 0) return false;
  /* O_EXCL never opens, follows, or waits on something that already has the name. */
  char tmp_path[TMT_MAX_PATH];
  int fd = -1;
  for (unsigned attempt = 0; fd < 0; attempt++) {
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.%u.tmp", path, attempt);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) return false;
#ifdef _WIN32
    fd = _open(tmp_path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_TEXT, _S_IREAD | _S_IWRITE);
#else
    fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
#endif
    if (fd < 0 && (errno != EEXIST || attempt >= 99)) return false;
  }
#ifdef _WIN32
  FILE *out = _fdopen(fd, "w");
  if (!out) _close(fd);
#else
  FILE *out = fdopen(fd, "w");
  if (!out) close(fd);
#endif
  if (!out) {
    remove(tmp_path);
    return false;
  }
  tmt_result_list kept = {0};
  bool ok = tmt_checkpoint_load_ex(path, expected_ctx, NULL, false, &kept, NULL, NULL, out);
  free(kept.items);
  if (ferror(out)) ok = false;
#ifndef _WIN32
  if (ok && (fflush(out) != 0 || fchmod(fileno(out), st.st_mode & 0777) != 0)) ok = false;
#endif
  if (fclose(out) != 0) ok = false;
  if (!ok || (cfg && !tmt_validate_output_paths(cfg, NULL, NULL, 0))) {
    remove(tmp_path);
    return false;
  }
#ifdef _WIN32
  remove(path);
#endif
  if (rename(tmp_path, path) != 0) {
    remove(tmp_path);
    return false;
  }
  return true;
}

/* Returns false when the path is not a regular file or cannot be read to the end. A record is
   one physical line, ended by LF or CR LF. It is counted in damaged_out and not loaded, so that
   its mutant runs again, when it is cut short, too long, or not a flat JSON object, when a key
   is repeated, or when a known field is missing or has the wrong type. TmtPulseConfig,
   TmtPulseRecord, and TmtPulseText (verified) decide tokens, grammar, numbers, and characters.
   The lines whose context matches are copied to matching_out if it is not NULL. */
bool tmt_checkpoint_load_ex(const char *path, const char *expected_ctx,
                            const char *expected_proof_ctx, bool reuse_proof_only,
                            tmt_result_list *done, size_t *mismatched_out, size_t *damaged_out,
                            FILE *matching_out) {
#define TMT_CK_TEXT(k, f) { k, &TmtPulseConfig_ty_string, offsetof(tmt_trial_result, f), sizeof(done->items->f) }
#define TMT_CK_BOOL(k, f) { k, &TmtPulseConfig_ty_bool, offsetof(tmt_trial_result, f), 0 }
  static const struct {
    const char *key;
    const uint8_t *type;
    size_t offset, cap;
  } fields[] = {
    TMT_CK_TEXT("id", mutant.finding_id), TMT_CK_TEXT("detail", detail),
    TMT_CK_BOOL("proofPassed", proof_passed), TMT_CK_BOOL("testRan", test_ran), TMT_CK_BOOL("testFailed", test_failed),
    TMT_CK_BOOL("testTimedOut", test_timed_out), TMT_CK_BOOL("hasTrace", has_trace), TMT_CK_BOOL("reached", reached),
    TMT_CK_BOOL("diverged", diverged), TMT_CK_BOOL("hasWitness", has_witness), TMT_CK_BOOL("graceExited", grace_exited),
    TMT_CK_BOOL("graceEscalated", grace_escalated), TMT_CK_BOOL("ignoredKillable", ignored_killable)
  };
#undef TMT_CK_TEXT
#undef TMT_CK_BOOL
  if (mismatched_out) *mismatched_out = 0;
  if (damaged_out) *damaged_out = 0;
  struct stat st;
  if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false; /* opening a FIFO would block */
  FILE *fp = fopen(path, "rb"); /* a Windows text stream would end at the first Ctrl-Z */
  if (!fp) return false;
  /* Readers and reset must not copy an unvalidated suffix while its
     writer is still checking for drift. */
#ifdef _WIN32
  OVERLAPPED offset = {0};
  offset.OffsetHigh = 0x7fffffff;
  bool locked = LockFileEx((HANDLE)_get_osfhandle(_fileno(fp)), LOCKFILE_FAIL_IMMEDIATELY,
                           0, 1, 0, &offset) != 0;
#else
  bool locked = flock(fileno(fp), LOCK_SH | LOCK_NB) == 0;
#endif
  if (!locked) { fclose(fp); return false; }
  const bool any_ctx = !expected_ctx || !expected_ctx[0];
  bool ok = true;
  int c = 0;
  while (c != EOF) {
    char line[CHECKPOINT_LINE_MAX + 1]; /* with room for the CR of a CR LF */
    uint32_t len = 0;
    bool intact = true;
    while ((c = fgetc(fp)) != EOF && c != '\n') {
      if (len < sizeof(line) - 1) line[len++] = (char)c;
      else intact = false;
    }
    if (ferror(fp)) { ok = false; break; }
    if (c == '\n' && len > 0 && line[len - 1] == '\r') len--;
    if (len >= CHECKPOINT_LINE_MAX) intact = false;
    line[len] = '\0';
    if (intact && strspn(line, " \t\r") == len) continue;

    tmt_trial_result r;
    memset(&r, 0, sizeof(r));
    char keys[CHECKPOINT_LINE_MAX]; /* every key so far, each with its NUL */
    keys[0] = '\0';
    size_t keys_len = 0;
    const char *key = keys;
    char verdict_name[32] = "";
    bool has_ctx = false, ctx_match = false, proof_ctx_match = false, has_test_timed_out = false;
    uint32_t pos = 0;
    uint8_t state = TmtPulseConfig_st_start;
    while (intact && state != TmtPulseConfig_st_accepted) {
      TmtPulseConfig_token tok = TmtPulseConfig_next_token((uint8_t *)line, len, pos);
      const bool in_key = state == TmtPulseConfig_st_first_key || state == TmtPulseConfig_st_key;
      const bool in_value = state == TmtPulseConfig_st_value;
      const bool is_string = tok.kind == TmtPulseConfig_tok_string;
      state = TmtPulseRecord_record_step(state, tok.kind);
      pos = tok.stop;
      intact = state != TmtPulseConfig_st_error;
      if (!intact || !(in_value || (in_key && is_string))) continue;

      /* A decoded string is never longer than its token, so neither buffer can overflow. */
      char text[CHECKPOINT_LINE_MAX];
      text[0] = '\0';
      bool overflow = false;
      if (is_string) {
        intact = cfg_read_json_string(line, len, tok, text, sizeof(text), &overflow) && !overflow;
        if (!intact) break;
      }
      if (in_key) {
        for (size_t at = 0; intact && at < keys_len; at += strlen(keys + at) + 1) {
          intact = strcmp(keys + at, text) != 0;
        }
        key = memcpy(keys + keys_len, text, strlen(text) + 1);
        keys_len += strlen(text) + 1;
        continue;
      }

      const bool is_uint = tok.kind == TmtPulseConfig_tok_uint;
      const bool is_num = is_uint || (tok.kind == TmtPulseConfig_tok_other &&
        TmtPulseRecord_is_number((uint8_t *)line, len, tok.first, tok.stop));
      if (tok.kind == TmtPulseConfig_tok_other && !is_num) intact = false;
      if (strcmp(key, "ctx") == 0) {
        if (!is_string) intact = false;
        has_ctx = true;
        ctx_match = any_ctx || strcmp(text, expected_ctx) == 0;
      } else if (strcmp(key, "proofCtx") == 0) {
        if (!is_string) intact = false;
        proof_ctx_match = expected_proof_ctx && expected_proof_ctx[0] && strcmp(text, expected_proof_ctx) == 0;
      } else if (strcmp(key, "verdict") == 0) {
        if (!is_string || strlen(text) >= sizeof(verdict_name)) intact = false;
        else memcpy(verdict_name, text, strlen(text) + 1);
      } else if (strcmp(key, "verdictCode") == 0) {
        TmtPulseConfig_bounded_uint code = { false, 0 };
        if (is_uint) {
          code = TmtPulseConfig_read_uint((uint8_t *)line, len, tok.first, tok.stop,
                                          TmtPulseTypes_verdict_proof_killed, TmtPulseTypes_verdict_ignored);
        }
        if (!code.in_range) intact = false;
        r.verdict = (uint8_t)code.value;
      } else if (strcmp(key, "witness") == 0 || strcmp(key, "synthesizedThreshold") == 0) {
        char *end = NULL;
        errno = 0;
        long long n = strtoll(line + tok.first, &end, 10);
        if (!is_num || errno != 0 || end != line + tok.stop) intact = false;
        if (key[0] == 'w') r.witness_val = (int64_t)n;
        else r.synthesized_threshold = (int64_t)n;
      } else if (strcmp(key, "durationMs") == 0) {
        r.duration_ms = strtod(line + tok.first, NULL);
        if (!is_num || !(r.duration_ms >= 0.0 && r.duration_ms < 1e15)) intact = false;
      } else if (strcmp(key, "detail") == 0) {
        /* The writer replaces each invalid byte with U+FFFD, which can exceed the buffer. */
        tmt_utf8_truncate_inplace(text, sizeof(r.detail) - 1);
      }
      for (size_t f = 0; intact && f < sizeof(fields) / sizeof(fields[0]); f++) {
        if (strcmp(key, fields[f].key) != 0) continue;
        char *field = (char *)&r + fields[f].offset;
        const bool on = tok.kind == TmtPulseConfig_tok_true;
        if (!TmtPulseConfig_value_has_type(*fields[f].type, tok.kind)) intact = false;
        else if (!is_string) memcpy(field, &on, sizeof(on));
        else if (strlen(text) >= fields[f].cap) intact = false;
        else memcpy(field, text, strlen(text) + 1);
        if (strcmp(key, "testTimedOut") == 0) has_test_timed_out = true;
      }
    }
    if (!intact || !has_ctx || !r.mutant.finding_id[0] || r.verdict == 0 ||
        (verdict_name[0] && strcmp(verdict_name, tmt_verdict_name(r.verdict)) != 0)) {
      if (damaged_out) (*damaged_out)++;
      continue;
    }
    if (!ctx_match && !(reuse_proof_only && proof_ctx_match)) {
      if (mismatched_out) (*mismatched_out)++;
      continue;
    }
    if (matching_out) fprintf(matching_out, "%s\n", line);
    /* Records from before 0.12.0 do not say whether the Layer 2 test timed out. */
    if (!has_test_timed_out) {
      r.test_timed_out = r.verdict == TmtPulseTypes_verdict_timeout && r.proof_passed && r.test_ran;
    }
    if (done->count >= done->capacity) {
      size_t ncap = done->capacity ? done->capacity * 2 : 64;
      tmt_trial_result *ni = (tmt_trial_result *)realloc(done->items, ncap * sizeof(*ni));
      if (!ni) { ok = false; break; }
      done->items = ni;
      done->capacity = ncap;
    }
    done->items[done->count++] = r;
  }
  fclose(fp);
  return ok;
}

bool tmt_checkpoint_load(const char *path, const char *expected_ctx,
                         tmt_result_list *done, size_t *mismatched_out) {
  return tmt_checkpoint_load_ex(path, expected_ctx, NULL, false, done, mismatched_out, NULL, NULL);
}

bool tmt_checkpoint_append_ex(const char *path, const char *ctx, const char *proof_ctx,
                              const tmt_trial_result *res, tmt_config *cfg) {
  FILE *fp = cfg ? cfg->checkpoint_stream : NULL;
  if (fp) {
    /* The input scan is tied to the open file description. Check the
       directory entry on every append, and rescan if a hard link appears. */
#ifdef _WIN32
    HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    BY_HANDLE_FILE_INFORMATION current, named;
    if (h == INVALID_HANDLE_VALUE) return false;
    bool same = GetFileInformationByHandle(h, &named) &&
                GetFileInformationByHandle((HANDLE)_get_osfhandle(_fileno(fp)), &current) &&
                current.dwVolumeSerialNumber == named.dwVolumeSerialNumber &&
                current.nFileIndexHigh == named.nFileIndexHigh && current.nFileIndexLow == named.nFileIndexLow;
    CloseHandle(h);
    if (!same || (current.nNumberOfLinks != 1 && !tmt_validate_output_paths(cfg, fp, NULL, 0))) return false;
#else
    struct stat current, named;
    if (fstat(fileno(fp), &current) || stat(path, &named) || current.st_dev != named.st_dev ||
        current.st_ino != named.st_ino ||
        (current.st_nlink != 1 && !tmt_validate_output_paths(cfg, fp, NULL, 0))) return false;
#endif
  } else {
    /* Never open a FIFO, which would block, or create the target of a dangling link. */
    struct stat st;
    if (lstat(path, &st) == 0 && (stat(path, &st) != 0 || !S_ISREG(st.st_mode))) return false;
    /* Check and inspect the same file description that receives the record.
       A write-only checkpoint still accepts records after a read failure. */
    bool readable = true;
#ifdef _WIN32
    fp = fopen(path, "a+b");
    if (!fp && errno == EACCES) {
      readable = false;
      fp = fopen(path, "ab");
    }
#else
    int fd = open(path, O_RDWR | O_APPEND | O_CREAT | O_NONBLOCK | O_CLOEXEC, 0666);
    if (fd < 0 && errno == EACCES) {
      readable = false;
      fd = open(path, O_WRONLY | O_APPEND | O_NONBLOCK | O_CLOEXEC);
    }
    if (fd < 0) return false;
    fp = fdopen(fd, readable ? "a+" : "a");
    if (!fp) close(fd);
#endif
    if (!fp) return false;
    if (cfg) {
#ifdef _WIN32
      OVERLAPPED offset = {0};
      offset.OffsetHigh = 0x7fffffff;
      bool locked = LockFileEx((HANDLE)_get_osfhandle(_fileno(fp)), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                               0, 1, 0, &offset) != 0;
#else
      bool locked = flock(fileno(fp), LOCK_EX | LOCK_NB) == 0;
#endif
      if (!locked) {
        fclose(fp);
        return false;
      }
    }
    if (cfg && !tmt_validate_output_paths(cfg, fp, NULL, 0)) {
      fclose(fp);
      return false;
    }
#ifndef _WIN32
    struct stat named;
    if (fstat(fileno(fp), &st) || !S_ISREG(st.st_mode) || stat(path, &named) ||
        st.st_dev != named.st_dev || st.st_ino != named.st_ino) {
      fclose(fp);
      return false;
    }
#endif
    bool partial_line = !readable || (fseek(fp, -1, SEEK_END) == 0 && fgetc(fp) != '\n');
    if (ferror(fp) || fseek(fp, 0, SEEK_END)) {
      fclose(fp);
      return false;
    }
    if (cfg) {
#ifdef _WIN32
      cfg->checkpoint_start = _ftelli64(fp);
#else
      cfg->checkpoint_start = ftello(fp);
#endif
      if (cfg->checkpoint_start < 0) { fclose(fp); return false; }
      cfg->checkpoint_stream = fp;
    }
    if (partial_line) fputc('\n', fp);
  }
  fprintf(fp, "{\"ctx\":");
  json_escape(fp, ctx ? ctx : "");
  if (proof_ctx && proof_ctx[0]) {
    fprintf(fp, ",\"proofCtx\":");
    json_escape(fp, proof_ctx);
  }
  fprintf(fp, ",\"id\":");
  json_escape(fp, res->mutant.finding_id);
  fprintf(fp, ",\"verdictCode\":%u,\"verdict\":", (unsigned)res->verdict);
  json_escape(fp, tmt_verdict_name(res->verdict));
  fprintf(fp, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"hasTrace\":%s,"
              "\"reached\":%s,\"diverged\":%s,\"hasWitness\":%s,\"graceExited\":%s,\"graceEscalated\":%s,"
              "\"ignoredKillable\":%s,\"witness\":%lld,\"synthesizedThreshold\":%lld,\"durationMs\":%.2f",
          res->proof_passed ? "true" : "false",
          res->test_ran ? "true" : "false",
          res->test_failed ? "true" : "false",
          res->has_trace ? "true" : "false",
          res->reached ? "true" : "false",
          res->diverged ? "true" : "false",
          res->has_witness ? "true" : "false",
          res->grace_exited ? "true" : "false",
          res->grace_escalated ? "true" : "false",
          res->ignored_killable ? "true" : "false",
          (long long)res->witness_val,
          (long long)res->synthesized_threshold,
          res->duration_ms);
  if (res->test_timed_out) {
    fprintf(fp, ",\"testTimedOut\":true");
  }
  if (res->detail[0]) {
    fprintf(fp, ",\"detail\":");
    json_escape(fp, res->detail);
  }
  fputs("}\n", fp);
  bool written = !ferror(fp);
  if (cfg) return fflush(fp) == 0 && written;
  return fclose(fp) == 0 && written;
}

bool tmt_checkpoint_append(const char *path, const char *ctx, const tmt_trial_result *res) {
  return tmt_checkpoint_append_ex(path, ctx, NULL, res, NULL);
}

static uint8_t parse_verdict_name(const char *name) {
  if (!name) return 0;
  if (strcmp(name, "proof_killed") == 0) return 1;
  if (strcmp(name, "spec_gap") == 0) return 2;
  if (strcmp(name, "input_gap") == 0) return 3;
  if (strcmp(name, "assertion_gap") == 0) return 4;
  if (strcmp(name, "survived") == 0) return 5;
  if (strcmp(name, "unreached") == 0) return 6;
  if (strcmp(name, "timeout") == 0) return 7;
  if (strcmp(name, "ignored") == 0) return 8;
  return 0;
}

static void skip_json_ws(const char **pp) {
  const char *p = *pp;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  *pp = p;
}

static bool append_utf8_buf(char *out, size_t cap, size_t *len, uint32_t cp, bool reject_truncation) {
  char tmp[4];
  size_t n = 0;
  if (cp == 0) return false; /* Reject embedded NUL in JSON strings */
  if (cp <= 0x7F) {
    tmp[n++] = (char)cp;
  } else if (cp <= 0x7FF) {
    tmp[n++] = (char)(0xC0 | (cp >> 6));
    tmp[n++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp <= 0xFFFF) {
    if (cp >= 0xD800 && cp <= 0xDFFF) return false; /* Lone surrogate */
    tmp[n++] = (char)(0xE0 | (cp >> 12));
    tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    tmp[n++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp <= 0x10FFFF) {
    tmp[n++] = (char)(0xF0 | (cp >> 18));
    tmp[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
    tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    tmp[n++] = (char)(0x80 | (cp & 0x3F));
  } else {
    return false;
  }
  if (!out || cap == 0) return true;
  if (*len + n >= cap) {
    return !reject_truncation;
  }
  memcpy(out + *len, tmp, n);
  *len += n;
  return true;
}

static bool read_json_quoted_strict(const char **pp, char *out, size_t cap, bool reject_truncation) {
  const char *p = *pp;
  if (*p != '"') return false;
  p++;
  size_t len = 0;
  while (*p && *p != '"') {
    unsigned char uc = (unsigned char)*p++;
    if (uc < 0x20) return false; /* unescaped control char */
    if (uc == '\\') {
      if (!*p) return false;
      char esc = *p++;
      if (esc == 'u') {
        uint32_t u1 = 0;
        if (!p[0] || !p[1] || !p[2] || !p[3] || !parse_hex4(p, &u1)) return false;
        p += 4;
        if (u1 >= 0xD800 && u1 <= 0xDBFF) {
          if (p[0] != '\\' || p[1] != 'u') return false;
          uint32_t u2 = 0;
          if (!p[2] || !p[3] || !p[4] || !p[5] || !parse_hex4(p + 2, &u2)) return false;
          if (u2 < 0xDC00 || u2 > 0xDFFF) return false;
          p += 6;
          u1 = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
        } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
          return false;
        }
        if (!append_utf8_buf(out, cap, &len, u1, reject_truncation)) return false;
        continue;
      }
      char ch = 0;
      switch (esc) {
        case '"':  ch = '"'; break;
        case '\\': ch = '\\'; break;
        case '/':  ch = '/'; break;
        case 'b':  ch = '\b'; break;
        case 'f':  ch = '\f'; break;
        case 'n':  ch = '\n'; break;
        case 'r':  ch = '\r'; break;
        case 't':  ch = '\t'; break;
        default:   return false;
      }
      if (out && cap > 0) {
        if (len + 1 >= cap) {
          if (reject_truncation) return false;
        } else {
          out[len++] = ch;
        }
      }
      continue;
    }
    if (out && cap > 0) {
      if (len + 1 >= cap) {
        if (reject_truncation) return false;
      } else {
        out[len++] = (char)uc;
      }
    }
  }
  if (*p != '"') return false;
  p++;
  if (out && cap > 0) out[len] = '\0';
  *pp = p;
  return true;
}

static bool skip_json_value_depth(const char **pp, int depth) {
  if (depth > 64) return false;
  skip_json_ws(pp);
  const char *p = *pp;
  if (!*p) return false;
  if (*p == '"') {
    return read_json_quoted_strict(pp, NULL, 0, false);
  }
  if (*p == '{') {
    p++;
    skip_json_ws(&p);
    if (*p == '}') { *pp = p + 1; return true; }
    for (;;) {
      skip_json_ws(&p);
      if (*p != '"') return false;
      if (!read_json_quoted_strict(&p, NULL, 0, false)) return false;
      skip_json_ws(&p);
      if (*p != ':') return false;
      p++;
      if (!skip_json_value_depth(&p, depth + 1)) return false;
      skip_json_ws(&p);
      if (*p == '}') { *pp = p + 1; return true; }
      if (*p != ',') return false;
      p++;
    }
  }
  if (*p == '[') {
    p++;
    skip_json_ws(&p);
    if (*p == ']') { *pp = p + 1; return true; }
    for (;;) {
      if (!skip_json_value_depth(&p, depth + 1)) return false;
      skip_json_ws(&p);
      if (*p == ']') { *pp = p + 1; return true; }
      if (*p != ',') return false;
      p++;
    }
  }
  if (strncmp(p, "true", 4) == 0) { *pp = p + 4; return true; }
  if (strncmp(p, "false", 5) == 0) { *pp = p + 5; return true; }
  if (strncmp(p, "null", 4) == 0) { *pp = p + 4; return true; }
  /* JSON number */
  if (*p == '-' || (*p >= '0' && *p <= '9')) {
    if (*p == '-') p++;
    if (*p == '0') {
      p++;
    } else if (*p >= '1' && *p <= '9') {
      while (*p >= '0' && *p <= '9') p++;
    } else {
      return false;
    }
    if (*p == '.') {
      p++;
      if (*p < '0' || *p > '9') return false;
      while (*p >= '0' && *p <= '9') p++;
    }
    if (*p == 'e' || *p == 'E') {
      p++;
      if (*p == '+' || *p == '-') p++;
      if (*p < '0' || *p > '9') return false;
      while (*p >= '0' && *p <= '9') p++;
    }
    *pp = p;
    return true;
  }
  return false;
}

static bool skip_json_value(const char **pp) {
  return skip_json_value_depth(pp, 0);
}

static bool add_prior_killed_entry(tmt_result_index *index, const tmt_trial_result *entry) {
  tmt_result_list *rows = &index->rows;
  const tmt_mutant *m = &entry->mutant;
  uint64_t hash = tmt_fnv1a64_update(tmt_fnv1a64(m->finding_id, strlen(m->finding_id)),
                                     m->file_hash, strlen(m->file_hash));
  if (rows->count) {
    for (size_t n = index->heads[hash % rows->capacity]; n; n = rows->items[n - 1].next_match) {
      tmt_trial_result *r = &rows->items[n - 1];
      if (strcmp(r->mutant.finding_id, m->finding_id) || strcmp(r->mutant.file_hash, m->file_hash)) continue;
      if (r->verdict != 1 && entry->verdict == 1) {
        size_t next = r->next_match;
        *r = *entry;
        r->next_match = next;
      }
      return true;
    }
  }
  if (rows->count >= 65536) return false;
  if (rows->count == rows->capacity) {
    size_t cap = rows->capacity ? rows->capacity * 2 : 64;
    size_t *heads = calloc(cap, sizeof(*heads));
    if (!heads) return false;
    tmt_trial_result *items = realloc(rows->items, cap * sizeof(*items));
    if (!items) { free(heads); return false; }
    free(index->heads);
    index->heads = heads;
    rows->items = items;
    rows->capacity = cap;
    for (size_t i = 0; i < rows->count; i++) {
      const tmt_mutant *old = &items[i].mutant;
      uint64_t h = tmt_fnv1a64_update(tmt_fnv1a64(old->finding_id, strlen(old->finding_id)),
                                      old->file_hash, strlen(old->file_hash));
      items[i].next_match = heads[h % cap];
      heads[h % cap] = i + 1;
    }
  }
  size_t bucket = hash % rows->capacity;
  rows->items[rows->count] = *entry;
  rows->items[rows->count].next_match = index->heads[bucket];
  index->heads[bucket] = ++rows->count;
  return true;
}

bool tmt_prior_report_load_killed(const char *path, tmt_result_index *out_killed,
                                  char *err, size_t err_cap) {
  if (!path || !path[0] || !out_killed) {
    if (err && err_cap > 0) snprintf(err, err_cap, "invalid --skip-killed-from path");
    return false;
  }
  size_t len = 0;
  char *data = tmt_read_file(path, &len);
  if (!data) {
    if (err && err_cap > 0) snprintf(err, err_cap, "cannot read --skip-killed-from report '%s'", path);
    return false;
  }
  if (memchr(data, '\0', len) != NULL) {
    free(data);
    if (err && err_cap > 0) {
      snprintf(err, err_cap, "invalid --skip-killed-from report '%s' (contains NUL byte)", path);
    }
    return false;
  }

  const char *p = data;
  skip_json_ws(&p);
  if (*p != '{') {
    free(data);
    if (err && err_cap > 0) {
      snprintf(err, err_cap, "invalid --skip-killed-from report '%s' (expected JSON object)", path);
    }
    return false;
  }
  p++;

  tmt_result_index staged = {0};
  bool found_results = false;
  bool syntax_ok = false;

  skip_json_ws(&p);
  if (*p == '}') {
    p++;
    syntax_ok = true;
  } else {
    for (;;) {
      skip_json_ws(&p);
      if (*p != '"') break;
      char key[64] = "";
      if (!read_json_quoted_strict(&p, key, sizeof(key), false)) break;
      skip_json_ws(&p);
      if (*p != ':') break;
      p++;
      skip_json_ws(&p);

      if (strcmp(key, "results") == 0) {
        if (*p != '[') {
          if (err && err_cap > 0) {
            snprintf(err, err_cap, "invalid --skip-killed-from report '%s' (\"results\" is not an array)", path);
          }
          free(staged.heads); free(staged.rows.items);
          free(data);
          return false;
        }
        found_results = true;
        p++;
        skip_json_ws(&p);
        bool arr_ok = false;
        if (*p == ']') {
          p++;
          arr_ok = true;
        } else {
          for (;;) {
            skip_json_ws(&p);
            if (*p != '{') break;
            p++;
            tmt_trial_result r;
            memset(&r, 0, sizeof(r));
            char verdict_str[32] = "";
            bool obj_ok = false;
            skip_json_ws(&p);
            if (*p == '}') {
              p++;
              obj_ok = true;
            } else {
              for (;;) {
                skip_json_ws(&p);
                if (*p != '"') break;
                char ikey[64] = "";
                if (!read_json_quoted_strict(&p, ikey, sizeof(ikey), false)) break;
                skip_json_ws(&p);
                if (*p != ':') break;
                p++;
                skip_json_ws(&p);
                if (strcmp(ikey, "id") == 0) {
                  if (!read_json_quoted_strict(&p, r.mutant.finding_id, sizeof(r.mutant.finding_id), true)) break;
                } else if (strcmp(ikey, "verdict") == 0) {
                  if (!read_json_quoted_strict(&p, verdict_str, sizeof(verdict_str), true)) break;
                } else if (strcmp(ikey, "fileHash") == 0) {
                  if (!read_json_quoted_strict(&p, r.mutant.file_hash, sizeof(r.mutant.file_hash), true)) break;
                } else if (strcmp(ikey, "detail") == 0) {
                  if (!read_json_quoted_strict(&p, r.detail, sizeof(r.detail), false)) break;
                } else if (strcmp(ikey, "proofPassed") == 0) {
                  if (strncmp(p, "true", 4) == 0) { r.proof_passed = true; p += 4; }
                  else if (strncmp(p, "false", 5) == 0) { r.proof_passed = false; p += 5; }
                  else break;
                } else if (strcmp(ikey, "testRan") == 0) {
                  if (strncmp(p, "true", 4) == 0) { r.test_ran = true; p += 4; }
                  else if (strncmp(p, "false", 5) == 0) { r.test_ran = false; p += 5; }
                  else break;
                } else if (strcmp(ikey, "testFailed") == 0) {
                  if (strncmp(p, "true", 4) == 0) { r.test_failed = true; p += 4; }
                  else if (strncmp(p, "false", 5) == 0) { r.test_failed = false; p += 5; }
                  else break;
                } else if (strcmp(ikey, "testTimedOut") == 0) {
                  if (strncmp(p, "true", 4) == 0) { r.test_timed_out = true; p += 4; }
                  else if (strncmp(p, "false", 5) == 0) { r.test_timed_out = false; p += 5; }
                  else break;
                } else if (strcmp(ikey, "infraError") == 0) {
                  if (strncmp(p, "true", 4) == 0) { r.infra_error = true; p += 4; }
                  else if (strncmp(p, "false", 5) == 0) { r.infra_error = false; p += 5; }
                  else break;
                } else {
                  if (!skip_json_value(&p)) break;
                }
                skip_json_ws(&p);
                if (*p == '}') { p++; obj_ok = true; break; }
                if (*p != ',') break;
                p++;
              }
            }
            if (!obj_ok) break;

            r.verdict = parse_verdict_name(verdict_str);
            bool is_killed = !r.infra_error && r.mutant.finding_id[0] != '\0' &&
                             (r.verdict == 1 || (r.verdict == 2 && r.test_ran && r.test_failed));
            if (is_killed) {
              r.skipped_from_prior = true;
              r.duration_ms = 0.0;
              if (!r.detail[0]) {
                snprintf(r.detail, sizeof(r.detail), "killed in prior report");
              }
              if (!add_prior_killed_entry(&staged, &r)) {
                free(staged.heads); free(staged.rows.items);
                free(data);
                if (err && err_cap > 0) snprintf(err, err_cap, "out of memory loading --skip-killed-from report '%s'", path);
                return false;
              }
            }

            skip_json_ws(&p);
            if (*p == ']') { p++; arr_ok = true; break; }
            if (*p != ',') break;
            p++;
          }
        }
        if (!arr_ok) break;
      } else {
        if (!skip_json_value(&p)) break;
      }

      skip_json_ws(&p);
      if (*p == '}') { p++; syntax_ok = true; break; }
      if (*p != ',') break;
      p++;
    }
  }

  if (syntax_ok) {
    skip_json_ws(&p);
    if (*p != '\0') syntax_ok = false;
  }

  if (!syntax_ok) {
    free(staged.heads); free(staged.rows.items);
    free(data);
    if (err && err_cap > 0) {
      snprintf(err, err_cap, "invalid --skip-killed-from report '%s' (malformed JSON)", path);
    }
    return false;
  }

  if (!found_results) {
    free(staged.heads); free(staged.rows.items);
    free(data);
    if (err && err_cap > 0) {
      snprintf(err, err_cap, "invalid --skip-killed-from report '%s' (missing \"results\" array)", path);
    }
    return false;
  }

  for (size_t i = 0; i < staged.rows.count; i++) {
    if (!add_prior_killed_entry(out_killed, &staged.rows.items[i])) {
      free(staged.heads); free(staged.rows.items);
      free(data);
      if (err && err_cap > 0) snprintf(err, err_cap, "out of memory merging --skip-killed-from report '%s'", path);
      return false;
    }
  }
  free(staged.heads); free(staged.rows.items);
  free(data);
  return true;
}

typedef struct {
  char file[TMT_MAX_PATH];
  size_t total;
  size_t proof_killed;
  size_t gaps;
  size_t unreached;
  size_t timeout;
  size_t ignored;
  size_t baselined;
  size_t unevaluated;
  size_t infra_error;
  size_t other_rendered;
} tmt_file_summary;

static tmt_file_summary *build_file_summaries(const tmt_result_list *results, size_t *out_count) {
  *out_count = 0;
  if (!results || results->count == 0) return NULL;
  size_t cap = 16;
  tmt_file_summary *list = (tmt_file_summary *)calloc(cap, sizeof(*list));
  if (!list) return NULL;
  size_t count = 0;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    const char *fpath = r->mutant.file[0] ? r->mutant.file : "<unknown>";
    size_t idx = count;
    for (size_t k = 0; k < count; k++) {
      if (strcmp(list[k].file, fpath) == 0) { idx = k; break; }
    }
    if (idx == count) {
      if (count >= cap) {
        size_t ncap = cap * 2;
        tmt_file_summary *nl = (tmt_file_summary *)realloc(list, ncap * sizeof(*nl));
        if (!nl) { free(list); return NULL; }
        list = nl;
        cap = ncap;
      }
      memset(&list[count], 0, sizeof(list[count]));
      snprintf(list[count].file, sizeof(list[count].file), "%s", fpath);
      count++;
    }
    tmt_file_summary *fs = &list[idx];
    if (r->unevaluated) {
      fs->unevaluated++;
      continue;
    }
    fs->total++;
    if (r->suppressed_by_baseline) {
      fs->baselined++;
      continue;
    }
    if (r->infra_error) {
      fs->infra_error++;
      fs->other_rendered++;
      continue;
    }
    switch (r->verdict) {
      case 1: fs->proof_killed++; break;
      case 2:
      case 3:
      case 4:
      case 5: fs->gaps++; fs->other_rendered++; break;
      case 6: fs->unreached++; break;
      case 7: fs->timeout++; fs->other_rendered++; break;
      case 8:
        fs->ignored++;
        if (r->ignored_killable) fs->other_rendered++;
        break;
      default: break;
    }
  }
  *out_count = count;
  return list;
}

static bool is_unreached_only_file(const tmt_file_summary *list, size_t count, const char *file) {
  if (!list || !file) return false;
  for (size_t i = 0; i < count; i++) {
    if (strcmp(list[i].file, file) == 0) {
      return list[i].unreached >= 2 && list[i].unreached == list[i].total && list[i].unevaluated == 0;
    }
  }
  return false;
}

static void format_ignore_hint(const char *rule_name, uint32_t col, const char *repl,
                               char *out, size_t cap) {
  char short_rule[64];
  tmt_short_rule_name(rule_name, short_rule, sizeof(short_rule));
  /* A selector is a single line of comma-separated entries. */
  if (repl && strpbrk(repl, ",]\r\n")) repl = NULL;
  if (col > 0 && repl && repl[0]) {
    snprintf(out, cap, "// tmt:ignore[%s@%u:%s] equivalent", short_rule, col, repl);
  } else if (repl && repl[0]) {
    snprintf(out, cap, "// tmt:ignore[%s:%s] equivalent", short_rule, repl);
  } else if (col > 0) {
    snprintf(out, cap, "// tmt:ignore[%s@%u] equivalent", short_rule, col);
  } else {
    snprintf(out, cap, "// tmt:ignore[%s] equivalent", short_rule);
  }
}

void tmt_md_escape_cell(FILE *out, const char *s) {
  if (!s) return;
  for (const char *p = s; *p; p++) {
    if (*p == '|') fputs("\\|", out);
    else if (*p == '\n' || *p == '\r') fputc(' ', out);
    else if (*p == '\\') fputs("\\\\", out);
    else if (*p == '`') fputs("\\`", out);
    else if (*p == '*') fputs("\\*", out);
    else if (*p == '_') fputs("\\_", out);
    else if (*p == '~') fputs("\\~", out);
    else if (*p == '[') fputs("\\[", out);
    else if (*p == ']') fputs("\\]", out);
    else if (*p == '<') fputs("&lt;", out);
    else if (*p == '>') fputs("&gt;", out);
    else fputc(*p, out);
  }
}

void tmt_md_code_span_cell(FILE *out, const char *s) {
  if (!s) { fputs("``", out); return; }
  size_t max_run = 0, cur_run = 0;
  for (const char *p = s; *p; p++) {
    if (*p == '`') {
      cur_run++;
      if (cur_run > max_run) max_run = cur_run;
    } else {
      cur_run = 0;
    }
  }
  size_t fence = max_run + 1;
  size_t len = strlen(s);
  bool need_pad = (len > 0 && (s[0] == '`' || s[len - 1] == '`' || s[0] == ' ' || s[len - 1] == ' '));
  for (size_t i = 0; i < fence; i++) fputc('`', out);
  if (need_pad) fputc(' ', out);
  for (const char *p = s; *p; p++) {
    if (*p == '|') fputs("\\|", out);
    else if (*p == '\n' || *p == '\r') fputc(' ', out);
    else fputc(*p, out);
  }
  if (need_pad) fputc(' ', out);
  for (size_t i = 0; i < fence; i++) fputc('`', out);
}

static void md_escape_text(FILE *out, const char *s) {
  if (!s) return;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    if (c == '\n' || c == '\r' || c == '\t') fputc(' ', out);
    else if (c < 0x20 || c == 0x7f) fprintf(out, "\\\\x%02x", (unsigned)c);
    else if (c == '\\') fputs("\\\\", out);
    else if (c == '<') fputs("&lt;", out);
    else if (c == '>') fputs("&gt;", out);
    else if (c == '[') fputs("\\[", out);
    else if (c == ']') fputs("\\]", out);
    else if (c == '`') fputs("\\`", out);
    else if (c == '*') fputs("\\*", out);
    else if (c == '_') fputs("\\_", out);
    else if (c == '~') fputs("\\~", out);
    else fputc((int)c, out);
  }
}

static bool config_is_filtered_scope(const tmt_config *cfg) {
  if (!cfg) return false;
  return cfg->has_line_scope || cfg->fn_filter_count > 0 || cfg->since_rev[0] ||
         cfg->shard_total > 0 || cfg->only_rule_count > 0 || cfg->exclude_rule_count > 0;
}

static void md_code_span(FILE *out, const char *s) {
  if (!s) { fputs("``", out); return; }
  size_t max_run = 0, cur_run = 0;
  for (const char *p = s; *p; p++) {
    if (*p == '`') {
      cur_run++;
      if (cur_run > max_run) max_run = cur_run;
    } else {
      cur_run = 0;
    }
  }
  size_t fence = max_run + 1;
  size_t len = strlen(s);
  bool need_pad = (len > 0 && (s[0] == '`' || s[len - 1] == '`' || s[0] == ' ' || s[len - 1] == ' '));
  for (size_t i = 0; i < fence; i++) fputc('`', out);
  if (need_pad) fputc(' ', out);
  for (const char *p = s; *p; p++) {
    if (*p == '\n' || *p == '\r') fputc(' ', out);
    else fputc(*p, out);
  }
  if (need_pad) fputc(' ', out);
  for (size_t i = 0; i < fence; i++) fputc('`', out);
}

/* Appends the Layer 2 (--test-cmd) outcome to a trial's `detail` so that a
   `spec_gap` the tests killed reads differently from one nothing killed.
   Nothing is appended when Layer 2 did not run, or when it timed out without
   --test-timeout-as-killed (the detail already says so and the verdict is
   `timeout`). The result stays within `cap` (cut on a UTF-8 boundary); a
   detail with no room left is kept as is. */
void tmt_append_layer2_outcome(char *detail, size_t cap, bool test_ran, bool test_failed,
                               bool test_timed_out) {
  if (!detail || cap == 0 || !test_ran) return;
  if (test_timed_out && !test_failed) return;
  const char *outcome = !test_failed ? "--test-cmd passed"
                      : (test_timed_out ? "--test-cmd timed out (killed)" : "--test-cmd failed (killed)");
  const char *nul = (const char *)memchr(detail, '\0', cap);
  if (!nul) return;
  size_t len = (size_t)(nul - detail);
  if (len + 1 >= cap) return;
  snprintf(detail + len, cap - len, "%s%s", len > 0 ? "; " : "", outcome);
  tmt_utf8_truncate_inplace(detail, cap - 1);
}

static void emit_sanitized_text(FILE *out, const char *s) {
  if (!s) return;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    if (c == '\n' || c == '\r' || c == '\t') {
      fputc(' ', out);
    } else if (c < 0x20 || c == 0x7f) {
      fprintf(out, "\\x%02x", (unsigned)c);
    } else {
      fputc((int)c, out);
    }
  }
}

static void format_loc(const char *file, uint32_t line, uint32_t col, char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (col >= 1) {
    snprintf(out, cap, "%s:%u:%u", file ? file : "", line, col);
  } else {
    snprintf(out, cap, "%s:%u", file ? file : "", line);
  }
}

static bool can_show_hint(const tmt_trial_result *r) {
  if (r->unevaluated || r->suppressed_by_baseline || r->infra_error ||
      !r->proof_passed || r->test_failed || r->test_timed_out) return false;
  return r->verdict == 2 || r->verdict == 5;
}

static const char *pal_result_hint(const tmt_trial_result *r) {
  return can_show_hint(r) ? r->mutant.pal_hint : NULL;
}

static size_t count_pal_hints(const tmt_result_list *results) {
  size_t count = 0;
  for (size_t i = 0; i < results->count; i++) {
    if (pal_result_hint(&results->items[i])) count++;
  }
  return count;
}

static void emit_text(const tmt_config *cfg, const tmt_result_list *results,
                      const tmt_report_meta *meta, FILE *out) {
  size_t evaluated = 0, proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, test_timeouts = 0, ignored = 0, suppressed = 0;
  size_t grace_exited = 0, grace_escalated = 0, ignored_killable = 0, skipped_prior = 0, unevaluated = 0;
  size_t spec_gaps_killed_by_test = 0, infra_errors = 0;
  bool layer2_ran = false;
  bool verbose = (cfg && cfg->verbose);

  if (meta && meta->baseline_failed) {
    fprintf(out, "BASELINE FAILED (%s): %s\n",
            meta->baseline_stage[0] ? meta->baseline_stage : "unknown",
            meta->baseline_error[0] ? meta->baseline_error : "baseline failed");
    if (meta->baseline_timings && meta->baseline_timing_count > 0) {
      fprintf(out, "Baseline timings:\n");
      for (size_t i = 0; i < meta->baseline_timing_count; i++) {
        const tmt_baseline_timing *bt = &meta->baseline_timings[i];
        fprintf(out, "  %s: %.1fs (%s)\n", bt->file, bt->duration_ms / 1000.0, bt->status);
      }
    }
    return;
  }

  if (meta && meta->trace_baseline_failed && meta->trace_warning[0]) {
    fprintf(out, "WARNING: %s\n", meta->trace_warning);
  }

  size_t file_sum_count = 0;
  tmt_file_summary *file_sums = build_file_summaries(results, &file_sum_count);

  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated) { unevaluated++; continue; }
    evaluated++;
    if (r->grace_exited) grace_exited++;
    if (r->grace_escalated) grace_escalated++;
    if (r->test_timed_out) test_timeouts++;
    if (r->ignored_killable) ignored_killable++;
    if (r->skipped_from_prior) skipped_prior++;
    if (r->test_ran) layer2_ran = true;
    if (r->suppressed_by_baseline) {
      suppressed++;
      if (verbose) {
        char loc_buf[TMT_MAX_PATH + 32];
        format_loc(r->mutant.file, r->mutant.cand.edit.line, r->mutant.cand.edit.col, loc_buf, sizeof(loc_buf));
        fprintf(out, "%-14s %s  [%s]  %s: `%s` -> `%s` (%s)\n",
                "SUPPRESSED", loc_buf,
                r->mutant.finding_id,
                tmt_rule_name(r->mutant.cand.rule_id),
                r->mutant.original_text, r->mutant.replacement_text,
                tmt_verdict_name(r->verdict));
      }
      continue;
    }
    if (r->verdict == 2 && r->test_failed) spec_gaps_killed_by_test++;
    if (r->infra_error) infra_errors++; /* its verdict says nothing about the mutant */
    else switch (r->verdict) {
      case 1: proof_killed++; break;
      case 2: spec_gaps++; break;
      case 3: input_gaps++; break;
      case 4: assertion_gaps++; break;
      case 5: survived++; break;
      case 6: unreached++; break;
      case 7: timeouts++; break;
      case 8: ignored++; break;
      default: break;
    }

    if (r->verdict == 1 || (r->verdict == 8 && !r->ignored_killable)) continue;
    if (r->verdict == 6 && !verbose && is_unreached_only_file(file_sums, file_sum_count, r->mutant.file)) {
      continue;
    }

    const char *label = "SURVIVED";
    if (r->verdict == 2) label = "SPEC GAP";
    else if (r->verdict == 3) label = "INPUT GAP";
    else if (r->verdict == 4) label = "ASSERTION GAP";
    else if (r->verdict == 6) label = "UNREACHED";
    else if (r->infra_error) label = "INFRA ERROR";
    else if (r->verdict == 7) label = "TIMEOUT";
    else if (r->verdict == 8 && r->ignored_killable) label = "IGNORED (KILL)";

    char loc_buf[TMT_MAX_PATH + 32];
    format_loc(r->mutant.file, r->mutant.cand.edit.line, r->mutant.cand.edit.col, loc_buf, sizeof(loc_buf));
    fprintf(out, "%-14s %s  [%s]  %s: `%s` -> `%s`\n",
            label, loc_buf,
            r->mutant.finding_id,
            tmt_rule_name(r->mutant.cand.rule_id),
            r->mutant.original_text, r->mutant.replacement_text);
    if (r->mutant.source_line[0]) {
      fprintf(out, "  | %s\n", r->mutant.source_line);
    }
    if (r->prior_disagreed && r->has_prior_killed) {
      fprintf(out, "  prior report: killed (%s) (disagreed with current runner)\n",
              tmt_verdict_name(r->prior_verdict));
    }
    const char *pal_hint = pal_result_hint(r);
    if (r->mutant.equal_endpoints && can_show_hint(r))
      fputs("  Equivalence candidate: " ENDPOINT_REASON "\n", out);
    if (pal_hint) fprintf(out, "  PAL runtime-equivalence candidate: %s\n", pal_hint);
    char ignore_hint[160];
    format_ignore_hint(tmt_rule_name(r->mutant.cand.rule_id),
                       r->mutant.cand.edit.col, r->mutant.replacement_text,
                       ignore_hint, sizeof(ignore_hint));
    if (r->verdict == 2) {
      fprintf(out, "  F* proof accepted the mutated implementation%s\n",
              r->test_timed_out ? " (caught by Layer 2 test timeout)"
                                : (r->test_failed ? " (caught by Layer 2 test)" : ""));
      if (r->test_timed_out && r->detail[0]) {
        fputs("  ", out);
        emit_sanitized_text(out, r->detail);
        fputc('\n', out);
      }
      fprintf(out, "  strengthen `ensures` / refinement contract (or suppress if equivalent: `%s`)\n",
              ignore_hint);
    } else if (r->verdict == 3 && r->has_witness) {
      fprintf(out, "  F* proof and tests accepted mutant; missing witness input = %lld\n",
              (long long)r->witness_val);
      fprintf(out, "  suppress if equivalent: `%s`\n", ignore_hint);
    } else if (r->verdict == 4) {
      fprintf(out, "  F* proof accepted mutant and runtime trace diverged, yet tests passed\n");
      fprintf(out, "  suppress if equivalent: `%s`\n", ignore_hint);
    } else if (r->verdict == 5) {
      fprintf(out, "  F* proof and Layer 2 tests accepted mutant\n");
      fprintf(out, "  suppress if equivalent: `%s`\n", ignore_hint);
    } else if (r->verdict == 7 && r->detail[0]) {
      fputs("  ", out);
      emit_sanitized_text(out, r->detail);
      fputc('\n', out);
    } else if (r->verdict == 8 && r->ignored_killable && r->detail[0]) {
      fputs("  ", out);
      emit_sanitized_text(out, r->detail);
      fputc('\n', out);
    }
  }

  if (!verbose && file_sums) {
    bool is_filtered = config_is_filtered_scope(cfg);
    for (size_t i = 0; i < file_sum_count; i++) {
      if (file_sums[i].unreached >= 2 && file_sums[i].unreached == file_sums[i].total &&
          file_sums[i].unevaluated == 0) {
        fprintf(out, "UNREACHED      %s (%zu unreached edits%s)\n",
                file_sums[i].file, file_sums[i].unreached,
                is_filtered ? "" : "; consider --exclude");
      }
    }
  }

  if (file_sums && file_sum_count > 1) {
    fprintf(out, "\nPer-file summary:\n");
    for (size_t i = 0; i < file_sum_count; i++) {
      const tmt_file_summary *fs = &file_sums[i];
      fprintf(out, "  %s: %zu total, %zu proof_killed, %zu gap(s)",
              fs->file, fs->total, fs->proof_killed, fs->gaps);
      if (fs->unreached > 0) fprintf(out, ", %zu unreached", fs->unreached);
      if (fs->timeout > 0) fprintf(out, ", %zu timeout", fs->timeout);
      if (fs->infra_error > 0) fprintf(out, ", %zu infra_error", fs->infra_error);
      if (fs->ignored > 0) fprintf(out, ", %zu ignored", fs->ignored);
      if (fs->baselined > 0) fprintf(out, ", %zu baselined", fs->baselined);
      if (fs->unevaluated > 0) fprintf(out, ", %zu unevaluated", fs->unevaluated);
      fprintf(out, "\n");
    }
  }
  free(file_sums);

  size_t total_uneval = (meta && meta->unevaluated_count > unevaluated) ? meta->unevaluated_count : unevaluated;
  fprintf(out, "\nSummary: %zu total | %zu proof_killed | %zu spec_gap", evaluated, proof_killed, spec_gaps);
  /* Break spec_gap down whenever Layer 2 ran, so 0 also says "none were test-killed". */
  if (layer2_ran || spec_gaps_killed_by_test > 0) {
    fprintf(out, " | %zu spec_gap_killed_by_test", spec_gaps_killed_by_test);
  }
  fprintf(out,
          " | %zu input_gap | %zu assertion_gap | %zu survived | %zu unreached | %zu timeout | %zu ignored",
          input_gaps, assertion_gaps, survived, unreached, timeouts, ignored);
  if (infra_errors > 0) fprintf(out, " | %zu infra_error", infra_errors);
  size_t pal_hints = count_pal_hints(results);
  if (pal_hints > 0) fprintf(out, " | %zu pal_equivalence_hints", pal_hints);
  if (ignored_killable > 0) fprintf(out, " | %zu ignored_killable", ignored_killable);
  if (skipped_prior > 0) fprintf(out, " | %zu prior_report", skipped_prior);
  if (meta && meta->sampled_prior_killed > 0) fprintf(out, " | %zu sampled_prior_killed", meta->sampled_prior_killed);
  if (meta && meta->sampled_prior_disagreed > 0) fprintf(out, " | %zu sampled_prior_disagreed", meta->sampled_prior_disagreed);
  if (meta && meta->checkpoint_reused > 0) fprintf(out, " | reused %zu from checkpoint", meta->checkpoint_reused);
  if (test_timeouts > 0) fprintf(out, " | %zu test_timeout", test_timeouts);
  if (grace_exited > 0) fprintf(out, " | %zu grace_exited", grace_exited);
  if (grace_escalated > 0) fprintf(out, " | %zu forced_kill", grace_escalated);
  if (suppressed > 0) fprintf(out, " | %zu baselined", suppressed);
  if (meta && meta->baseline_mismatched > 0) fprintf(out, " | %zu baseline_mismatched", meta->baseline_mismatched);
  if (total_uneval == 0 && meta && meta->incomplete && meta->gate_reason_count > 0) {
    fputs(" | incomplete (", out);
    for (size_t i = 0; i < meta->gate_reason_count; i++) fprintf(out, "%s%s", i ? ", " : "", meta->gate_reasons[i]);
    fputs(")", out);
  } else if ((meta && meta->incomplete) || total_uneval > 0) {
    fprintf(out, " | %zu unevaluated (incomplete)", total_uneval);
  }
  if (meta && meta->baseline_skipped) {
    fprintf(out, " | baseline skipped (%s)",
            meta->baseline_skip_reason[0] ? meta->baseline_skip_reason : "cached");
  }
  if (meta) {
    fprintf(out, " | scope: %s", meta->check_dependents ? "module+dependents" : "module");
  }
  fprintf(out, "\n");
}

static void emit_markdown(const tmt_config *cfg, const tmt_result_list *results,
                          const tmt_report_meta *meta, FILE *out) {
  bool verbose = (cfg && cfg->verbose);

  if (meta && meta->baseline_failed) {
    fprintf(out, "# Targeted Mutation Report (Baseline Failed)\n\n");
    fputs("- **Stage:** ", out);
    md_code_span(out, meta->baseline_stage[0] ? meta->baseline_stage : "unknown");
    fputc('\n', out);
    fputs("- **Error:** ", out);
    md_escape_text(out, meta->baseline_error[0] ? meta->baseline_error : "baseline failed");
    fputc('\n', out);
    if (meta->baseline_timings && meta->baseline_timing_count > 0) {
      fprintf(out, "\n## Baseline Timings\n\n| File | Duration | Status |\n|---|---:|---|\n");
      for (size_t i = 0; i < meta->baseline_timing_count; i++) {
        const tmt_baseline_timing *bt = &meta->baseline_timings[i];
        fputs("| ", out);
        tmt_md_code_span_cell(out, bt->file);
        fprintf(out, " | %.1fs | ", bt->duration_ms / 1000.0);
        tmt_md_escape_cell(out, bt->status);
        fprintf(out, " |\n");
      }
    }
    return;
  }

  size_t evaluated = 0, proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, test_timeouts = 0, ignored = 0, suppressed = 0;
  size_t grace_exited = 0, grace_escalated = 0, ignored_killable = 0, skipped_prior = 0, unevaluated = 0;
  size_t spec_gaps_killed_by_test = 0, infra_errors = 0;
  bool layer2_ran = false;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated) { unevaluated++; continue; }
    evaluated++;
    if (r->grace_exited) grace_exited++;
    if (r->grace_escalated) grace_escalated++;
    if (r->test_timed_out) test_timeouts++;
    if (r->ignored_killable) ignored_killable++;
    if (r->skipped_from_prior) skipped_prior++;
    if (r->test_ran) layer2_ran = true;
    if (r->suppressed_by_baseline) { suppressed++; continue; }
    if (r->verdict == 2 && r->test_failed) spec_gaps_killed_by_test++;
    if (r->infra_error) infra_errors++; /* its verdict says nothing about the mutant */
    else switch (r->verdict) {
      case 1: proof_killed++; break;
      case 2: spec_gaps++; break;
      case 3: input_gaps++; break;
      case 4: assertion_gaps++; break;
      case 5: survived++; break;
      case 6: unreached++; break;
      case 7: timeouts++; break;
      case 8: ignored++; break;
      default: break;
    }
  }
  size_t total_uneval = (meta && meta->unevaluated_count > unevaluated) ? meta->unevaluated_count : unevaluated;
  bool is_incomplete = (meta && meta->incomplete) || total_uneval > 0;
  size_t total_gaps = spec_gaps + input_gaps + assertion_gaps + survived;

  fprintf(out, "# Targeted Mutation Report\n\n");
  if (total_uneval == 0 && meta && meta->incomplete && meta->gate_reason_count > 0) {
    fputs("> **Incomplete run:** ", out);
    for (size_t i = 0; i < meta->gate_reason_count; i++) fprintf(out, "%s`%s`", i ? ", " : "", meta->gate_reasons[i]);
    fputs("\n\n", out);
  } else if (is_incomplete) {
    fprintf(out, "> **Incomplete run:** %zu mutant(s) were not evaluated.\n\n", total_uneval);
  }
  if (meta && meta->trace_baseline_failed && meta->trace_warning[0]) {
    fputs("> **Warning:** ", out);
    md_escape_text(out, meta->trace_warning);
    fputs("\n\n", out);
  }
  if (meta && meta->wt_cleaned_count > 0) {
    fprintf(out, "> **Working tree:** cleaned %zu newly created file(s).\n\n", meta->wt_cleaned_count);
  }
  if (meta && meta->wt_changed_count > 0) {
    fprintf(out, "> **Working tree drift:** %zu file(s) changed during analysis.\n\n", meta->wt_changed_count);
  }

  fprintf(out, "## Summary\n\n");
  fprintf(out, "| Metric | Count |\n|---|---:|\n");
  fprintf(out, "| Total evaluated | %zu |\n", evaluated);
  fprintf(out, "| Proof killed | %zu |\n", proof_killed);
  fprintf(out, "| Spec gap | %zu |\n", spec_gaps);
  if (layer2_ran || spec_gaps_killed_by_test > 0) {
    fprintf(out, "| Spec gap (killed by --test-cmd) | %zu |\n", spec_gaps_killed_by_test);
  }
  fprintf(out, "| Input gap | %zu |\n", input_gaps);
  fprintf(out, "| Assertion gap | %zu |\n", assertion_gaps);
  fprintf(out, "| Survived | %zu |\n", survived);
  fprintf(out, "| Unreached | %zu |\n", unreached);
  fprintf(out, "| Timeout | %zu |\n", timeouts);
  if (test_timeouts > 0) fprintf(out, "| Test timeout | %zu |\n", test_timeouts);
  if (infra_errors > 0) fprintf(out, "| Infrastructure error | %zu |\n", infra_errors);
  fprintf(out, "| Ignored | %zu |\n", ignored);
  size_t pal_hints = count_pal_hints(results);
  if (pal_hints > 0) fprintf(out, "| PAL runtime-equivalence candidates | %zu |\n", pal_hints);
  if (ignored_killable > 0) fprintf(out, "| Ignored (killable) | %zu |\n", ignored_killable);
  if (skipped_prior > 0) fprintf(out, "| Skipped (prior report) | %zu |\n", skipped_prior);
  if (meta && meta->sampled_prior_killed > 0) fprintf(out, "| Sampled (prior killed) | %zu |\n", meta->sampled_prior_killed);
  if (meta && meta->sampled_prior_disagreed > 0) fprintf(out, "| Sampled (prior disagreed) | %zu |\n", meta->sampled_prior_disagreed);
  if (meta && meta->checkpoint_reused > 0) fprintf(out, "| Reused (checkpoint) | %zu |\n", meta->checkpoint_reused);
  if (suppressed > 0) fprintf(out, "| Suppressed (baseline) | %zu |\n", suppressed);
  if (meta && meta->baseline_mismatched > 0) fprintf(out, "| Baseline mismatched | %zu |\n", meta->baseline_mismatched);
  if (grace_exited > 0) fprintf(out, "| Grace exited | %zu |\n", grace_exited);
  if (grace_escalated > 0) fprintf(out, "| Forced kill (SIGKILL) | %zu |\n", grace_escalated);
  if (is_incomplete) fprintf(out, "| Unevaluated | %zu |\n", total_uneval);
  if (meta && meta->baseline_skipped) {
    fputs("| Baseline | skipped (", out);
    tmt_md_escape_cell(out, meta->baseline_skip_reason[0] ? meta->baseline_skip_reason : "cached");
    fputs(") |\n", out);
  }
  if (meta) {
    fprintf(out, "| Verification scope | %s |\n", meta->check_dependents ? "module+dependents" : "module");
  }

  bool compact = (cfg && cfg->markdown_summary);
  size_t file_sum_count = 0;
  tmt_file_summary *file_sums = build_file_summaries(results, &file_sum_count);
  if (file_sums && file_sum_count > 0) {
    if (compact) {
      fprintf(out, "\n<details>\n<summary>Per-File Summary (%zu %s)</summary>\n\n",
              file_sum_count, file_sum_count == 1 ? "file" : "files");
    } else {
      fprintf(out, "\n## Per-File Summary\n\n");
    }
    fprintf(out, "| File | Total | Proof Killed | Gaps | Unreached | Timeout | Ignored | Baselined |\n");
    fprintf(out, "|---|---:|---:|---:|---:|---:|---:|---:|\n");
    for (size_t i = 0; i < file_sum_count; i++) {
      const tmt_file_summary *fs = &file_sums[i];
      fputs("| ", out);
      tmt_md_code_span_cell(out, fs->file);
      fprintf(out, " | %zu | %zu | %zu | %zu | %zu | %zu | %zu |\n",
              fs->total, fs->proof_killed, fs->gaps, fs->unreached,
              fs->timeout, fs->ignored, fs->baselined);
    }
    if (compact) {
      fprintf(out, "\n</details>\n");
    }
  }

  size_t rendered_findings = 0;
  size_t total_renderable_findings = 0;
  if (compact) {
    for (size_t i = 0; i < results->count; i++) {
      const tmt_trial_result *r = &results->items[i];
      if (r->unevaluated) continue;
      if (r->suppressed_by_baseline) {
        if (!verbose) continue;
      } else {
        if (r->verdict == 1 || (r->verdict == 8 && !r->ignored_killable)) continue;
        if (r->verdict == 6 && !verbose && is_unreached_only_file(file_sums, file_sum_count, r->mutant.file)) {
          continue;
        }
      }
      total_renderable_findings++;
    }
  }
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated) continue;
    if (r->suppressed_by_baseline) {
      if (!verbose) continue;
    } else {
      if (r->verdict == 1 || (r->verdict == 8 && !r->ignored_killable)) continue;
      if (r->verdict == 6 && !verbose && is_unreached_only_file(file_sums, file_sum_count, r->mutant.file)) {
        continue;
      }
    }
    if (rendered_findings == 0) {
      if (compact) {
        fprintf(out, "\n<details>\n<summary>Findings (%zu)</summary>\n\n", total_renderable_findings);
      } else {
        fprintf(out, "\n## Findings\n\n");
      }
    }
    rendered_findings++;

    const char *label = "SURVIVED";
    if (r->suppressed_by_baseline) label = "SUPPRESSED";
    else if (r->verdict == 2) label = "SPEC GAP";
    else if (r->verdict == 3) label = "INPUT GAP";
    else if (r->verdict == 4) label = "ASSERTION GAP";
    else if (r->verdict == 6) label = "UNREACHED";
    else if (r->infra_error) label = "INFRA ERROR";
    else if (r->verdict == 7) label = "TIMEOUT";
    else if (r->verdict == 8 && r->ignored_killable) label = "IGNORED (KILL)";

    char loc_buf[TMT_MAX_PATH + 32];
    format_loc(r->mutant.file, r->mutant.cand.edit.line, r->mutant.cand.edit.col, loc_buf, sizeof(loc_buf));
    fprintf(out, "- **%s** ", label);
    md_code_span(out, loc_buf);
    fputs(" (", out);
    md_code_span(out, tmt_rule_name(r->mutant.cand.rule_id));
    fputs("): ", out);
    md_code_span(out, r->mutant.original_text);
    fputs(" -> ", out);
    md_code_span(out, r->mutant.replacement_text);
    if (r->mutant.enclosing_fn[0]) {
      fputs(" in ", out);
      md_code_span(out, r->mutant.enclosing_fn);
    }
    fputs(" (", out);
    md_code_span(out, r->mutant.finding_id);
    fputs(")\n", out);
    if (r->mutant.source_line[0]) {
      fputs("  - Source: ", out);
      md_code_span(out, r->mutant.source_line);
      fputc('\n', out);
    }
    if (r->prior_disagreed && r->has_prior_killed) {
      fputs("  - Prior report: killed (", out);
      md_code_span(out, tmt_verdict_name(r->prior_verdict));
      fputs(") (disagreed with current runner)\n", out);
    }
    const char *pal_hint = pal_result_hint(r);
    if (r->mutant.equal_endpoints && can_show_hint(r))
      fputs("  - Equivalence candidate: " ENDPOINT_REASON "\n", out);
    if (pal_hint) fprintf(out, "  - PAL runtime-equivalence candidate: %s\n", pal_hint);
    char ignore_hint[160];
    format_ignore_hint(tmt_rule_name(r->mutant.cand.rule_id),
                       r->mutant.cand.edit.col, r->mutant.replacement_text,
                       ignore_hint, sizeof(ignore_hint));
    if (!r->suppressed_by_baseline) {
      if (r->verdict == 2) {
        fprintf(out, "  - F* proof accepted mutant%s. Strengthen `ensures` / refinement or suppress with ",
                r->test_timed_out ? " (caught by Layer 2 test timeout)"
                                  : (r->test_failed ? " (caught by Layer 2 test)" : ""));
        md_code_span(out, ignore_hint);
        fputc('\n', out);
        if (r->test_timed_out && r->detail[0]) {
          fputs("  - Detail: ", out);
          md_escape_text(out, r->detail);
          fputc('\n', out);
        }
      } else if (r->verdict == 3 && r->has_witness) {
        fprintf(out, "  - Missing witness input: `%lld` (suppress if equivalent: ",
                (long long)r->witness_val);
        md_code_span(out, ignore_hint);
        fputs(")\n", out);
      } else if (r->verdict == 4) {
        fputs("  - Runtime trace diverged yet tests passed (suppress if equivalent: ", out);
        md_code_span(out, ignore_hint);
        fputs(")\n", out);
      } else if (r->verdict == 5) {
        fputs("  - F* proof and Layer 2 tests accepted mutant (suppress if equivalent: ", out);
        md_code_span(out, ignore_hint);
        fputs(")\n", out);
      } else if (r->detail[0]) {
        fputs("  - Detail: ", out);
        md_escape_text(out, r->detail);
        fputc('\n', out);
      }
    }
  }
  if (compact && rendered_findings > 0) {
    fprintf(out, "\n</details>\n");
  }

  bool any_unreached_agg = false;
  size_t unreached_agg_count = 0;
  if (!verbose && file_sums) {
    bool is_filtered = config_is_filtered_scope(cfg);
    if (compact) {
      for (size_t i = 0; i < file_sum_count; i++) {
        if (file_sums[i].unreached >= 2 && file_sums[i].unreached == file_sums[i].total &&
            file_sums[i].unevaluated == 0) {
          unreached_agg_count++;
        }
      }
    }
    for (size_t i = 0; i < file_sum_count; i++) {
      if (file_sums[i].unreached >= 2 && file_sums[i].unreached == file_sums[i].total &&
          file_sums[i].unevaluated == 0) {
        if (!any_unreached_agg) {
          if (compact) {
            fprintf(out, "\n<details>\n<summary>Unreached Files (%zu)</summary>\n\n", unreached_agg_count);
          } else {
            fprintf(out, "\n## Unreached Files\n\n");
          }
          any_unreached_agg = true;
        }
        fputs("- ", out);
        md_code_span(out, file_sums[i].file);
        fprintf(out, " (%zu unreached edits%s)\n", file_sums[i].unreached,
                is_filtered ? "" : "; consider `--exclude`");
      }
    }
    if (compact && any_unreached_agg) {
      fprintf(out, "\n</details>\n");
    }
  }

  if (rendered_findings == 0 && !any_unreached_agg && total_gaps == 0) {
    if (is_incomplete) {
      if (evaluated == 0) {
        fprintf(out, "\nNo mutants were evaluated (incomplete run).\n");
      }
    } else if (evaluated == 0) {
      fprintf(out, "\nNo mutation candidates were evaluated.\n");
    } else {
      fprintf(out, "\nNo surviving mutation gaps.\n");
    }
  }

  free(file_sums);
}

static void emit_json_item(const tmt_trial_result *r, FILE *out) {
  fprintf(out, "{\"id\":");
  json_escape(out, r->mutant.finding_id);
  fprintf(out, ",\"file\":");
  json_escape(out, r->mutant.file);
  fprintf(out, ",\"line\":%u,\"column\":%u,\"rule\":",
          r->mutant.cand.edit.line, r->mutant.cand.edit.col);
  json_escape(out, tmt_rule_name(r->mutant.cand.rule_id));
  fprintf(out, ",\"original\":");
  json_escape(out, r->mutant.original_text);
  fprintf(out, ",\"replacement\":");
  json_escape(out, r->mutant.replacement_text);
  if (r->mutant.file_hash[0]) {
    fprintf(out, ",\"fileHash\":");
    json_escape(out, r->mutant.file_hash);
  }
  if (r->mutant.enclosing_fn[0]) {
    fprintf(out, ",\"enclosingFn\":");
    json_escape(out, r->mutant.enclosing_fn);
  }
  fprintf(out, ",\"verdict\":");
  json_escape(out, tmt_verdict_name(r->verdict));
  fprintf(out, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"suppressed\":%s,\"durationMs\":%.2f",
          r->proof_passed ? "true" : "false",
          r->test_ran ? "true" : "false",
          r->test_failed ? "true" : "false",
          r->suppressed_by_baseline ? "true" : "false",
          r->duration_ms);
  if (r->test_timed_out) {
    fprintf(out, ",\"testTimedOut\":true");
  }
  if (r->grace_exited) {
    fprintf(out, ",\"graceExited\":true");
  }
  if (r->grace_escalated) {
    fprintf(out, ",\"graceEscalated\":true");
  }
  if (r->ignored_killable) {
    fprintf(out, ",\"ignoredKillable\":true");
  }
  if (r->skipped_from_prior) {
    fprintf(out, ",\"evidence\":\"prior-report\"");
  }
  if (r->sampled_prior_killed) {
    fprintf(out, ",\"sampledPriorKilled\":true");
  }
  if (r->has_prior_killed) {
    fprintf(out, ",\"priorKilled\":{\"verdict\":");
    json_escape(out, tmt_verdict_name(r->prior_verdict));
    fprintf(out, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s}",
            r->prior_proof_passed ? "true" : "false",
            r->prior_test_ran ? "true" : "false",
            r->prior_test_failed ? "true" : "false");
  }
  if (r->prior_disagreed) {
    fprintf(out, ",\"priorDisagreed\":true");
  }
  if (r->infra_error) {
    fprintf(out, ",\"infraError\":true");
  }
  if (r->has_witness) {
    fprintf(out, ",\"witness\":%lld,\"synthesizedThreshold\":%lld",
            (long long)r->witness_val, (long long)r->synthesized_threshold);
  }
  const char *pal_hint = pal_result_hint(r);
  if (r->mutant.equal_endpoints && can_show_hint(r))
    fputs(",\"equivalenceHint\":\"" ENDPOINT_REASON "\"", out);
  if (pal_hint) {
    fputs(",\"palEquivalenceHint\":", out);
    json_escape(out, pal_hint);
  }
  if (r->detail[0]) {
    fprintf(out, ",\"detail\":");
    json_escape(out, r->detail);
  }
  fprintf(out, "}");
}

static void emit_json(const tmt_config *cfg, const tmt_result_list *results,
                      const tmt_report_meta *meta, FILE *out) {
  size_t evaluated = 0, proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, test_timeouts = 0, ignored = 0;
  size_t grace_exited = 0, grace_escalated = 0, ignored_killable = 0, skipped_prior = 0, unevaluated = 0;
  size_t spec_gaps_killed_by_test = 0, infra_errors = 0;
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) { unevaluated++; continue; }
    evaluated++;
    if (results->items[i].verdict == 2 && results->items[i].test_failed) spec_gaps_killed_by_test++;
    if (results->items[i].grace_exited) grace_exited++;
    if (results->items[i].grace_escalated) grace_escalated++;
    if (results->items[i].test_timed_out) test_timeouts++;
    if (results->items[i].ignored_killable) ignored_killable++;
    if (results->items[i].skipped_from_prior) skipped_prior++;
    if (results->items[i].infra_error) infra_errors++;
    else switch (results->items[i].verdict) {
      case 1: proof_killed++; break;
      case 2: spec_gaps++; break;
      case 3: input_gaps++; break;
      case 4: assertion_gaps++; break;
      case 5: survived++; break;
      case 6: unreached++; break;
      case 7: timeouts++; break;
      case 8: ignored++; break;
      default: break;
    }
  }
  size_t total_uneval = (meta && meta->unevaluated_count > unevaluated) ? meta->unevaluated_count : unevaluated;
  bool baseline_failed = (meta && meta->baseline_failed);
  bool is_incomplete = baseline_failed || (meta && meta->incomplete) || total_uneval > 0;
  const char *eval_state = baseline_failed ? "baseline-failed" : (is_incomplete ? "incomplete" : "complete");
  bool has_trace_caps = (cfg && !cfg->proof_only && cfg->c_file[0] && cfg->c_test_cmd[0] &&
                         !(meta && meta->trace_baseline_failed));
  bool has_layer2 = (cfg && !cfg->proof_only && (cfg->test_cmd[0] || has_trace_caps));
  bool has_deps_cap = (meta ? meta->check_dependents : (cfg && cfg->check_dependents));
  fprintf(out,
    "{\n  \"schemaVersion\": %d,\n  \"tool\": \"targeted-mutation-fstar\",\n  \"version\": \"%s\",\n"
    "  \"evaluation\": \"%s\",\n"
    "  \"verificationScope\": \"%s\",\n"
    "  \"capabilities\": {\"toolVersion\": \"%s\", \"runner\": \"%s\", \"operandRecording\": %s, "
    "\"thresholdSynthesis\": %s, \"reachability\": %s, \"dependentsCheck\": %s},\n",
    TMT_SCHEMA_VERSION, TMT_VERSION, eval_state,
    has_deps_cap ? "module+dependents" : "module",
    TMT_VERSION,
    has_layer2 ? "fstar+layer2" : "fstar-proof-only",
    has_trace_caps ? "true" : "false",
    has_trace_caps ? "true" : "false",
    has_trace_caps ? "true" : "false",
    has_deps_cap ? "true" : "false");
  if (meta && meta->has_gate) {
    fprintf(out,
      "  \"gate\": {\"passed\": %s, \"exitCode\": %d, \"failOnGaps\": %s, \"failOnSpecGaps\": %s, \"failOnTimeout\": %s",
      meta->gate_passed ? "true" : "false",
      meta->gate_exit_code,
      meta->gate_fail_on_gaps ? "true" : "false",
      meta->gate_fail_on_spec_gaps ? "true" : "false",
      meta->gate_fail_on_timeout ? "true" : "false");
    if (meta->gate_has_min_completion_rate) {
      fprintf(out, ", \"minCompletionRate\": %u", meta->gate_min_completion_rate);
    }
    fprintf(out, ", \"reasons\": [");
    for (size_t gi = 0; gi < meta->gate_reason_count; gi++) {
      if (gi > 0) fprintf(out, ", ");
      json_escape(out, meta->gate_reasons[gi]);
    }
    fprintf(out, "]},\n");
  }
  if (baseline_failed) {
    fprintf(out, "  \"baselineStage\": ");
    json_escape(out, meta->baseline_stage[0] ? meta->baseline_stage : "unknown");
    fprintf(out, ",\n  \"baselineError\": ");
    json_escape(out, meta->baseline_error);
    fprintf(out, ",\n");
    if (meta->baseline_timings && meta->baseline_timing_count > 0) {
      fprintf(out, "  \"baselineTimings\": [\n");
      for (size_t i = 0; i < meta->baseline_timing_count; i++) {
        const tmt_baseline_timing *bt = &meta->baseline_timings[i];
        fprintf(out, "    {\"file\": ");
        json_escape(out, bt->file);
        fprintf(out, ", \"durationMs\": %.2f, \"status\": ", bt->duration_ms);
        json_escape(out, bt->status);
        fprintf(out, "}%s\n", (i + 1 < meta->baseline_timing_count) ? "," : "");
      }
      fprintf(out, "  ],\n");
    }
  }
  if (is_incomplete) {
    fprintf(out, "  \"incomplete\": true,\n  \"unevaluated\": %zu,\n", total_uneval);
  }
  if (meta && meta->baseline_skipped) {
    fprintf(out, "  \"baselineSkipped\": true,\n  \"baselineSkipReason\": ");
    json_escape(out, meta->baseline_skip_reason[0] ? meta->baseline_skip_reason : "cached");
    fprintf(out, ",\n");
  }
  if (meta && meta->trace_baseline_failed) {
    fprintf(out, "  \"traceBaselineFailed\": true,\n  \"traceWarning\": ");
    json_escape(out, meta->trace_warning);
    fprintf(out, ",\n");
  }
  if (meta && meta->wt_cleaned_count > 0) {
    fprintf(out, "  \"workingTreeCleaned\": %zu,\n", meta->wt_cleaned_count);
  }
  if (meta && meta->wt_changed_count > 0) {
    fprintf(out, "  \"workingTreeChanged\": %zu,\n  \"workingTreeFiles\": [", meta->wt_changed_count);
    for (size_t i = 0; i < meta->wt_changed_file_count; i++) {
      if (i > 0) fprintf(out, ", ");
      json_escape(out, meta->wt_changed_files[i]);
    }
    fprintf(out, "],\n");
  }
  fprintf(out,
    "  \"summary\": {\"total\": %zu, \"proofKilled\": %zu, \"specGap\": %zu, \"specGapKilledByTest\": %zu, "
    "\"inputGap\": %zu, "
    "\"assertionGap\": %zu, \"survived\": %zu, \"unreached\": %zu, \"timeout\": %zu, \"ignored\": %zu, "
    "\"graceExited\": %zu, \"graceEscalated\": %zu",
    evaluated, proof_killed, spec_gaps, spec_gaps_killed_by_test, input_gaps,
    assertion_gaps, survived, unreached, timeouts, ignored,
    grace_exited, grace_escalated);
  size_t pal_hints = count_pal_hints(results);
  if (pal_hints > 0) fprintf(out, ", \"palEquivalenceHints\": %zu", pal_hints);
  if (infra_errors > 0) fprintf(out, ", \"infraError\": %zu", infra_errors);
  if (test_timeouts > 0) {
    fprintf(out, ", \"testTimeout\": %zu", test_timeouts);
  }
  if ((meta && meta->audit_ignores) || ignored_killable > 0) {
    fprintf(out, ", \"ignoredKillable\": %zu", ignored_killable);
  }
  if ((meta && meta->has_prior_reports) || skipped_prior > 0) {
    fprintf(out, ", \"skippedFromPriorReport\": %zu", skipped_prior);
  }
  if (meta && meta->sampled_prior_killed > 0) {
    fprintf(out, ", \"sampledPriorKilled\": %zu", meta->sampled_prior_killed);
  }
  if (meta && meta->sampled_prior_disagreed > 0) {
    fprintf(out, ", \"sampledPriorDisagreed\": %zu", meta->sampled_prior_disagreed);
  }
  if (meta && meta->baseline_mismatched > 0) {
    fprintf(out, ", \"baselineMismatched\": %zu", meta->baseline_mismatched);
  }
  if (meta && (meta->has_checkpoint || meta->checkpoint_reused > 0)) {
    fprintf(out, ", \"reusedFromCheckpoint\": %zu", meta->checkpoint_reused);
  }
  if (is_incomplete) {
    fprintf(out, ", \"unevaluated\": %zu", total_uneval);
  }
  fprintf(out, "},\n  \"results\": [\n");
  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) continue;
    if (!first) fprintf(out, ",\n");
    first = false;
    fprintf(out, "    ");
    emit_json_item(&results->items[i], out);
  }
  if (!first) fputc('\n', out);
  fprintf(out, "  ]\n}\n");
}

static void emit_jsonl(const tmt_result_list *results, FILE *out) {
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) continue;
    emit_json_item(&results->items[i], out);
    fputc('\n', out);
  }
}

static bool is_rfc3986_unreserved(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
         c == '-' || c == '_' || c == '.' || c == '~';
}

static bool is_uri_path_sep(char c) {
#ifdef _WIN32
  return c == '/' || c == '\\';
#else
  return c == '/';
#endif
}

static bool encode_uri_segments(const char *p, char *out, size_t cap, size_t *pos_io, bool leading_slash) {
  static const char hex[] = "0123456789ABCDEF";
  size_t pos = *pos_io;
  size_t seg_count = 0;

  while (*p) {
    while (is_uri_path_sep(*p)) p++;
    if (!*p) break;
    const char *seg_start = p;
    while (*p && !is_uri_path_sep(*p)) {
      unsigned char uc = (unsigned char)*p;
      if (uc < 0x20 || uc == 0x7F) return false;
      p++;
    }
    size_t seg_len = (size_t)(p - seg_start);
    if (seg_len == 1 && seg_start[0] == '.') {
      continue;
    }
    if (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.') {
      return false; /* Reject parent-directory traversal */
    }
    if (seg_count > 0 || leading_slash) {
      if (pos + 1 >= cap) return false;
      out[pos++] = '/';
    }
    for (size_t i = 0; i < seg_len; i++) {
      unsigned char c = (unsigned char)seg_start[i];
      if (is_rfc3986_unreserved(c)) {
        if (pos + 1 >= cap) return false;
        out[pos++] = (char)c;
      } else {
        if (pos + 3 >= cap) return false;
        out[pos++] = '%';
        out[pos++] = hex[(c >> 4) & 0x0F];
        out[pos++] = hex[c & 0x0F];
      }
    }
    seg_count++;
  }
  if (seg_count == 0) return false;
  out[pos] = '\0';
  *pos_io = pos;
  return true;
}

bool tmt_sarif_encode_relative_uri(const char *path, char *out, size_t cap) {
  if (!path || !path[0] || !out || cap < 2) return false;
  /* Reject POSIX absolute, Windows root-relative (\foo), and UNC (//server or \\server) */
  if (path[0] == '/' || path[0] == '\\') return false;
  /* Reject Windows drive-letter paths (C:/... or C:\... or C:foo) */
  if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':') {
    return false;
  }
  size_t pos = 0;
  return encode_uri_segments(path, out, cap, &pos, false);
}

bool tmt_sarif_encode_uri(const char *path, char *out, size_t cap) {
  if (!path || !path[0] || !out || cap < 2) return false;
  if (tmt_sarif_encode_relative_uri(path, out, cap)) return true;
  /* Allow POSIX absolute path (non-UNC) as file:/// URI */
  if (path[0] == '/' && path[1] != '/' && path[1] != '\\') {
    const char *prefix = "file://";
    size_t plen = strlen(prefix);
    if (plen + 2 >= cap) return false;
    memcpy(out, prefix, plen);
    size_t pos = plen;
    return encode_uri_segments(path + 1, out, cap, &pos, true);
  }
  /* Allow Windows absolute drive path (C:/... or C:\...) as file:///C:/... URI */
  if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
      path[1] == ':' && (path[2] == '/' || path[2] == '\\')) {
    const char *prefix = "file:///";
    size_t plen = strlen(prefix);
    if (plen + 4 >= cap) return false;
    memcpy(out, prefix, plen);
    size_t pos = plen;
    out[pos++] = path[0];
    out[pos++] = ':';
    /* Normalize backslash separators in Windows drive paths even when tested on POSIX */
    char norm[TMT_MAX_PATH];
    size_t nlen = strlen(path + 3);
    if (nlen >= sizeof(norm)) return false;
    for (size_t i = 0; i <= nlen; i++) {
      norm[i] = (path[3 + i] == '\\') ? '/' : path[3 + i];
    }
    return encode_uri_segments(norm, out, cap, &pos, true);
  }
  return false;
}

static void emit_sarif(const tmt_result_list *results, const tmt_report_meta *meta, FILE *out) {
  /* Gate failures other than gaps also mean that the run did not do what was asked. */
  static const struct { const char *reason, *id, *text; } failures[] = {
    { "interrupted", "tmt/interrupted", "The run was interrupted by a signal." },
    { "baseline_read_failed", "tmt/baseline-read-failed", "Failed to read the baseline file." },
    { "baseline_write_failed", "tmt/baseline-write-failed", "Failed to write the baseline file." },
    { "checkpoint_read_failed", "tmt/checkpoint-read-failed", "Failed to read the checkpoint file." },
    { "checkpoint_write_failed", "tmt/checkpoint-write-failed", "Failed to write the checkpoint file." },
    { "timeout", "tmt/timeout", "A trial timed out and --fail-on-timeout is set." },
    { "min_completion_rate", "tmt/min-completion-rate", "The completion rate is below --min-completion-rate." }
  };
  const size_t failure_count = sizeof(failures) / sizeof(failures[0]);
  size_t item_uneval = 0;
  bool item_infra = false;
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) item_uneval++;
    else if (results->items[i].infra_error) item_infra = true;
  }
  const size_t uneval = (meta && meta->unevaluated_count > item_uneval) ? meta->unevaluated_count : item_uneval;
  bool gate_failure = false;
  for (size_t gi = 0; meta && gi < meta->gate_reason_count; gi++) {
    for (size_t f = 0; f < failure_count; f++) {
      if (strcmp(meta->gate_reasons[gi], failures[f].reason) == 0) gate_failure = true;
    }
  }
  const bool baseline_failed = meta && meta->baseline_failed;
  const bool incomplete = !baseline_failed &&
    (uneval > 0 || item_infra || (meta && meta->incomplete && !gate_failure));
  const bool exec_ok = !(baseline_failed || incomplete || gate_failure);
  fprintf(out,
    "{\n"
    "  \"$schema\": \"https://json.schemastore.org/sarif-2.1.0.json\",\n"
    "  \"version\": \"2.1.0\",\n"
    "  \"runs\": [{\n"
    "    \"tool\": {\n"
    "      \"driver\": {\n"
    "        \"name\": \"targeted-mutation-fstar\",\n"
    "        \"version\": \"%s\",\n"
    "        \"informationUri\": \"https://github.com/t-k/targeted-mutation-fstar\"\n"
    "      }\n"
    "    },\n"
    "    \"invocations\": [{\"executionSuccessful\": %s",
    TMT_VERSION, exec_ok ? "true" : "false");
  if (!exec_ok) {
    fputs(", \"toolExecutionNotifications\": [", out);
    const char *separator = "";
    if (baseline_failed) {
      char notif[768];
      snprintf(notif, sizeof(notif), "Baseline failed (%s): %s",
               meta->baseline_stage[0] ? meta->baseline_stage : "unknown",
               meta->baseline_error[0] ? meta->baseline_error : "baseline failed");
      tmt_utf8_truncate_inplace(notif, sizeof(notif) - 1);
      fprintf(out, "{\"descriptor\": {\"id\": \"tmt/baseline-failed\"}, \"level\": \"error\", \"message\": {\"text\": ");
      json_escape(out, notif);
      fputs("}}", out);
      separator = ", ";
    } else if (incomplete) {
      char notif[256];
      if (uneval > 0) {
        snprintf(notif, sizeof(notif), "Evaluation incomplete (%zu unevaluated mutant(s)).", uneval);
      } else {
        snprintf(notif, sizeof(notif), "Evaluation incomplete due to infrastructure error(s).");
      }
      fprintf(out, "{\"descriptor\": {\"id\": \"tmt/incomplete\"}, \"level\": \"warning\", \"message\": {\"text\": ");
      json_escape(out, notif);
      fputs("}}", out);
      separator = ", ";
    }
    for (size_t gi = 0; meta && gi < meta->gate_reason_count; gi++) {
      for (size_t f = 0; f < failure_count; f++) {
        if (strcmp(meta->gate_reasons[gi], failures[f].reason) != 0) continue;
        fprintf(out, "%s{\"descriptor\": {\"id\": \"%s\"}, \"level\": \"error\", \"message\": {\"text\": \"%s\"}}",
                separator, failures[f].id, failures[f].text);
        separator = ", ";
      }
    }
    fputc(']', out);
  }
  fprintf(out, "}],\n    \"results\": [\n");

  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated || r->suppressed_by_baseline || !is_gap_verdict(r->verdict)) continue;
    if (!first) fprintf(out, ",\n");
    first = false;
    const char *rule_name = tmt_rule_name(r->mutant.cand.rule_id);
    char norm_src[160] = "";
    if (r->mutant.source_line[0]) {
      tmt_normalize_source_context(r->mutant.source_line, norm_src, sizeof(norm_src));
    }
    char msg[768];
    int pos = snprintf(msg, sizeof(msg), "%s: `%s` -> `%s` (%s)",
                       tmt_verdict_name(r->verdict),
                       r->mutant.original_text, r->mutant.replacement_text,
                       rule_name);
    if (pos < 0) pos = 0;
    if ((size_t)pos >= sizeof(msg)) pos = (int)(sizeof(msg) - 1);
    if (r->mutant.enclosing_fn[0] && (size_t)pos + 1 < sizeof(msg)) {
      int n = snprintf(msg + pos, sizeof(msg) - (size_t)pos, " in %s", r->mutant.enclosing_fn);
      if (n > 0) pos += ((size_t)n < sizeof(msg) - (size_t)pos) ? n : (int)(sizeof(msg) - 1 - (size_t)pos);
    }
    if (norm_src[0] && (size_t)pos + 1 < sizeof(msg)) {
      int n = snprintf(msg + pos, sizeof(msg) - (size_t)pos, " — `%s`", norm_src);
      if (n > 0) pos += ((size_t)n < sizeof(msg) - (size_t)pos) ? n : (int)(sizeof(msg) - 1 - (size_t)pos);
    }
    if ((size_t)pos + 1 < sizeof(msg)) {
      int n = 0;
      if (r->verdict == 3 && r->has_witness) {
        n = snprintf(msg + pos, sizeof(msg) - (size_t)pos,
                     ". Missing witness input = %lld (synthesized threshold = %lld).",
                     (long long)r->witness_val, (long long)r->synthesized_threshold);
      } else if (r->verdict == 2) {
        n = snprintf(msg + pos, sizeof(msg) - (size_t)pos,
                     ". F* proof accepted mutated implementation%s; strengthen ensures/refinement contract.",
                     r->test_timed_out ? " (caught by Layer 2 test timeout)"
                                       : (r->test_failed ? " (caught by Layer 2 test)" : ""));
      } else if (r->verdict == 4) {
        n = snprintf(msg + pos, sizeof(msg) - (size_t)pos,
                     ". Runtime operand trace diverged yet Layer 2 tests passed; strengthen test assertions.");
      } else if (r->verdict == 5) {
        n = snprintf(msg + pos, sizeof(msg) - (size_t)pos,
                     ". F* proof and Layer 2 tests accepted mutant.");
      }
      if (n > 0) pos += ((size_t)n < sizeof(msg) - (size_t)pos) ? n : (int)(sizeof(msg) - 1 - (size_t)pos);
    }
    if (r->prior_disagreed && r->has_prior_killed && (size_t)pos + 1 < sizeof(msg)) {
      int n = snprintf(msg + pos, sizeof(msg) - (size_t)pos,
                       " Prior report: killed (%s) (disagreed with current runner).",
                       tmt_verdict_name(r->prior_verdict));
      if (n > 0) pos += ((size_t)n < sizeof(msg) - (size_t)pos) ? n : (int)(sizeof(msg) - 1 - (size_t)pos);
    }
    tmt_utf8_truncate_inplace(msg, sizeof(msg) - 1);

    char ignore_hint[160];
    format_ignore_hint(rule_name, r->mutant.cand.edit.col, r->mutant.replacement_text,
                       ignore_hint, sizeof(ignore_hint));

    const char *raw_uri_path = r->mutant.canonical_file[0] ? r->mutant.canonical_file : r->mutant.file;
    char encoded_uri[TMT_MAX_PATH * 3 + 16];
    bool uri_ok = tmt_sarif_encode_uri(raw_uri_path, encoded_uri, sizeof(encoded_uri));
    fprintf(out, "      {\"ruleId\": ");
    json_escape(out, rule_name);
    fprintf(out, ", \"level\": \"%s\", \"message\": {\"text\": ",
            r->verdict == 2 ? "warning" : "error");
    json_escape(out, msg);
    if (uri_ok) {
      fprintf(out, "}, \"locations\": [{\"physicalLocation\": {\"artifactLocation\": {\"uri\": ");
      json_escape(out, encoded_uri);
      if (r->mutant.cand.edit.line >= 1) {
        fprintf(out, "}, \"region\": {\"startLine\": %u", r->mutant.cand.edit.line);
        if (r->mutant.cand.edit.col >= 1) {
          fprintf(out, ", \"startColumn\": %u", r->mutant.cand.edit.col);
        }
        fprintf(out, "}}}]");
      } else {
        fprintf(out, "}}}]");
      }
    } else {
      fprintf(out, "}, \"locations\": []");
    }
    if (r->mutant.finding_id[0]) {
      fprintf(out, ", \"partialFingerprints\": {\"tmt/findingId/v1\": ");
      json_escape(out, r->mutant.finding_id);
      fputc('}', out);
    }
    fprintf(out, ", \"properties\": {\"findingId\": ");
    json_escape(out, r->mutant.finding_id);
    fprintf(out, ", \"verdict\": ");
    json_escape(out, tmt_verdict_name(r->verdict));
    fprintf(out, ", \"rule\": ");
    json_escape(out, rule_name);
    fprintf(out, ", \"original\": ");
    json_escape(out, r->mutant.original_text);
    fprintf(out, ", \"replacement\": ");
    json_escape(out, r->mutant.replacement_text);
    if (r->mutant.enclosing_fn[0]) {
      fprintf(out, ", \"enclosingFn\": ");
      json_escape(out, r->mutant.enclosing_fn);
    }
    if (norm_src[0]) {
      fprintf(out, ", \"sourceLine\": ");
      json_escape(out, norm_src);
    }
    fprintf(out, ", \"proofPassed\": %s, \"testRan\": %s, \"testFailed\": %s",
            r->proof_passed ? "true" : "false",
            r->test_ran ? "true" : "false",
            r->test_failed ? "true" : "false");
    if (r->test_timed_out) {
      fprintf(out, ", \"testTimedOut\": true");
    }
    if (r->has_witness) {
      fprintf(out, ", \"witness\": %lld, \"synthesizedThreshold\": %lld",
              (long long)r->witness_val, (long long)r->synthesized_threshold);
    }
    fprintf(out, ", \"ignoreSelector\": ");
    json_escape(out, ignore_hint);
    if (r->sampled_prior_killed) {
      fprintf(out, ", \"sampledPriorKilled\": true");
    }
    if (r->has_prior_killed) {
      fprintf(out, ", \"priorKilled\": {\"verdict\": ");
      json_escape(out, tmt_verdict_name(r->prior_verdict));
      fprintf(out, ", \"proofPassed\": %s, \"testRan\": %s, \"testFailed\": %s}",
              r->prior_proof_passed ? "true" : "false",
              r->prior_test_ran ? "true" : "false",
              r->prior_test_failed ? "true" : "false");
    }
    if (r->prior_disagreed) {
      fprintf(out, ", \"priorDisagreed\": true");
    }
    fprintf(out, "}}");
  }
  fprintf(out, "\n    ]\n  }]\n}\n");
}

void tmt_report_emit_ex(const tmt_config *cfg, const tmt_result_list *results,
                        const tmt_report_meta *meta, FILE *out) {
  switch (cfg->format) {
    case TMT_FMT_JSON:     emit_json(cfg, results, meta, out); break;
    case TMT_FMT_JSONL:    emit_jsonl(results, out); break;
    case TMT_FMT_SARIF:    emit_sarif(results, meta, out); break;
    case TMT_FMT_MARKDOWN: emit_markdown(cfg, results, meta, out); break;
    case TMT_FMT_TEXT:
    default:               emit_text(cfg, results, meta, out); break;
  }
}

void tmt_report_emit(const tmt_config *cfg, const tmt_result_list *results, FILE *out) {
  tmt_report_emit_ex(cfg, results, NULL, out);
}

typedef struct {
  char id[128];
  char file[TMT_MAX_PATH];
  uint32_t line;
  uint32_t column;
  char rule[64];
  char original[64];
  char replacement[64];
  char enclosing_fn[128];
  char source_line[160];
  char verdict[32];
  char evidence[64];
  char detail[256];
  bool proof_passed;
  bool test_ran;
  bool test_failed;
  bool test_timed_out;
  bool suppressed;
  bool grace_exited;
  bool grace_escalated;
  bool ignored_killable;
  bool infra_error;
  bool prior_disagreed;
  bool has_prior_killed;
  char prior_verdict[32];
  bool has_prior_proof_passed;
  bool prior_proof_passed;
  bool has_prior_test_ran;
  bool prior_test_ran;
  bool has_prior_test_failed;
  bool prior_test_failed;
  bool has_witness;
  int64_t witness;
  bool has_threshold;
  int64_t threshold;
  double duration_ms;
} tmt_explain_item;

static bool parse_json_int64_strict(const char **pp, int64_t *out) {
  const char *p = *pp;
  const char *q = p;
  if (*q == '-') q++;
  if (*q == '0') {
    q++;
  } else if (*q >= '1' && *q <= '9') {
    while (*q >= '0' && *q <= '9') q++;
  } else {
    return false;
  }
  /* Reject fractional or exponential notation for integer fields */
  if (*q == '.' || *q == 'e' || *q == 'E') return false;
  size_t n = (size_t)(q - p);
  if (n == 0 || n >= 32) return false;
  char tmp[32];
  memcpy(tmp, p, n);
  tmp[n] = '\0';
  errno = 0;
  char *endp = NULL;
  long long v = strtoll(tmp, &endp, 10);
  if (errno == ERANGE || !endp || *endp != '\0') return false;
  *out = (int64_t)v;
  *pp = q;
  return true;
}

static bool parse_json_double_strict(const char **pp, double *out) {
  const char *p = *pp;
  const char *q = p;
  if (*q == '-') q++;
  if (*q == '0') {
    q++;
  } else if (*q >= '1' && *q <= '9') {
    while (*q >= '0' && *q <= '9') q++;
  } else {
    return false;
  }
  if (*q == '.') {
    q++;
    if (*q < '0' || *q > '9') return false;
    while (*q >= '0' && *q <= '9') q++;
  }
  if (*q == 'e' || *q == 'E') {
    q++;
    if (*q == '+' || *q == '-') q++;
    if (*q < '0' || *q > '9') return false;
    while (*q >= '0' && *q <= '9') q++;
  }
  size_t n = (size_t)(q - p);
  if (n == 0 || n >= 128) return false;
  char tmp[128];
  memcpy(tmp, p, n);
  tmp[n] = '\0';
  errno = 0;
  char *endp = NULL;
  double v = strtod(tmp, &endp);
  if (errno == ERANGE || !endp || *endp != '\0' || !isfinite(v)) return false;
  *out = v;
  *pp = q;
  return true;
}

static bool parse_explain_item_object(const char **pp, tmt_explain_item *out) {
  const char *p = *pp;
  skip_json_ws(&p);
  if (*p != '{') return false;
  p++;
  tmt_explain_item it;
  memset(&it, 0, sizeof(it));
  bool obj_ok = false;
  skip_json_ws(&p);
  if (*p == '}') {
    p++;
    obj_ok = true;
  } else {
    for (;;) {
      skip_json_ws(&p);
      if (*p != '"') break;
      char ikey[64] = "";
      if (!read_json_quoted_strict(&p, ikey, sizeof(ikey), false)) break;
      skip_json_ws(&p);
      if (*p != ':') break;
      p++;
      skip_json_ws(&p);
      if (strcmp(ikey, "id") == 0) {
        if (!read_json_quoted_strict(&p, it.id, sizeof(it.id), true)) break;
      } else if (strcmp(ikey, "file") == 0) {
        if (!read_json_quoted_strict(&p, it.file, sizeof(it.file), true)) break;
      } else if (strcmp(ikey, "rule") == 0) {
        if (!read_json_quoted_strict(&p, it.rule, sizeof(it.rule), false)) break;
      } else if (strcmp(ikey, "original") == 0) {
        if (!read_json_quoted_strict(&p, it.original, sizeof(it.original), false)) break;
      } else if (strcmp(ikey, "replacement") == 0) {
        if (!read_json_quoted_strict(&p, it.replacement, sizeof(it.replacement), false)) break;
      } else if (strcmp(ikey, "enclosingFn") == 0) {
        if (!read_json_quoted_strict(&p, it.enclosing_fn, sizeof(it.enclosing_fn), false)) break;
      } else if (strcmp(ikey, "sourceLine") == 0) {
        if (!read_json_quoted_strict(&p, it.source_line, sizeof(it.source_line), false)) break;
      } else if (strcmp(ikey, "verdict") == 0) {
        if (!read_json_quoted_strict(&p, it.verdict, sizeof(it.verdict), false)) break;
      } else if (strcmp(ikey, "evidence") == 0) {
        if (!read_json_quoted_strict(&p, it.evidence, sizeof(it.evidence), false)) break;
      } else if (strcmp(ikey, "detail") == 0) {
        if (!read_json_quoted_strict(&p, it.detail, sizeof(it.detail), false)) break;
      } else if (strcmp(ikey, "line") == 0) {
        int64_t v = 0;
        if (!parse_json_int64_strict(&p, &v) || v < 1 || v > 4294967295LL) break;
        it.line = (uint32_t)v;
      } else if (strcmp(ikey, "column") == 0) {
        int64_t v = 0;
        if (!parse_json_int64_strict(&p, &v) || v < 1 || v > 4294967295LL) break;
        it.column = (uint32_t)v;
      } else if (strcmp(ikey, "witness") == 0) {
        if (!parse_json_int64_strict(&p, &it.witness)) break;
        it.has_witness = true;
      } else if (strcmp(ikey, "synthesizedThreshold") == 0) {
        if (!parse_json_int64_strict(&p, &it.threshold)) break;
        it.has_threshold = true;
      } else if (strcmp(ikey, "durationMs") == 0) {
        if (!parse_json_double_strict(&p, &it.duration_ms) || it.duration_ms < 0.0) break;
      } else if (strcmp(ikey, "proofPassed") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.proof_passed = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.proof_passed = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "testRan") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.test_ran = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.test_ran = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "testFailed") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.test_failed = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.test_failed = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "testTimedOut") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.test_timed_out = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.test_timed_out = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "suppressed") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.suppressed = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.suppressed = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "graceExited") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.grace_exited = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.grace_exited = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "graceEscalated") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.grace_escalated = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.grace_escalated = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "ignoredKillable") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.ignored_killable = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.ignored_killable = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "infraError") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.infra_error = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.infra_error = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "priorDisagreed") == 0) {
        if (strncmp(p, "true", 4) == 0) { it.prior_disagreed = true; p += 4; }
        else if (strncmp(p, "false", 5) == 0) { it.prior_disagreed = false; p += 5; }
        else break;
      } else if (strcmp(ikey, "priorKilled") == 0 && *p == '{') {
        p++;
        bool pk_ok = false;
        skip_json_ws(&p);
        if (*p == '}') {
          p++;
          pk_ok = true;
        } else {
          for (;;) {
            skip_json_ws(&p);
            if (*p != '"') break;
            char pkey[32] = "";
            if (!read_json_quoted_strict(&p, pkey, sizeof(pkey), false)) break;
            skip_json_ws(&p);
            if (*p != ':') break;
            p++;
            skip_json_ws(&p);
            if (strcmp(pkey, "verdict") == 0) {
              if (!read_json_quoted_strict(&p, it.prior_verdict, sizeof(it.prior_verdict), false)) break;
              it.has_prior_killed = true;
            } else if (strcmp(pkey, "proofPassed") == 0) {
              if (strncmp(p, "true", 4) == 0) { it.prior_proof_passed = true; it.has_prior_proof_passed = true; p += 4; }
              else if (strncmp(p, "false", 5) == 0) { it.prior_proof_passed = false; it.has_prior_proof_passed = true; p += 5; }
              else break;
            } else if (strcmp(pkey, "testRan") == 0) {
              if (strncmp(p, "true", 4) == 0) { it.prior_test_ran = true; it.has_prior_test_ran = true; p += 4; }
              else if (strncmp(p, "false", 5) == 0) { it.prior_test_ran = false; it.has_prior_test_ran = true; p += 5; }
              else break;
            } else if (strcmp(pkey, "testFailed") == 0) {
              if (strncmp(p, "true", 4) == 0) { it.prior_test_failed = true; it.has_prior_test_failed = true; p += 4; }
              else if (strncmp(p, "false", 5) == 0) { it.prior_test_failed = false; it.has_prior_test_failed = true; p += 5; }
              else break;
            } else {
              if (!skip_json_value(&p)) break;
            }
            skip_json_ws(&p);
            if (*p == '}') { p++; pk_ok = true; break; }
            if (*p != ',') break;
            p++;
          }
        }
        if (!pk_ok) break;
      } else {
        if (!skip_json_value(&p)) break;
      }
      skip_json_ws(&p);
      if (*p == '}') { p++; obj_ok = true; break; }
      if (*p != ',') break;
      p++;
    }
  }
  if (!obj_ok) return false;
  *out = it;
  *pp = p;
  return true;
}

static bool try_parse_jsonl_for_explain(const char *data,
                                        tmt_explain_item **out_items, size_t *out_count,
                                        bool *limit_exceeded_out, bool *oom_out) {
  if (limit_exceeded_out) *limit_exceeded_out = false;
  if (oom_out) *oom_out = false;
  const char *p = data;
  tmt_explain_item *items = NULL;
  size_t count = 0, cap = 0;
  for (;;) {
    if (count > 0) {
      /* Require at least one newline between consecutive JSONL records */
      bool saw_nl = false;
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        if (*p == '\n') saw_nl = true;
        p++;
      }
      if (*p == '\0') break;
      if (!saw_nl) { free(items); return false; }
    } else {
      skip_json_ws(&p);
      if (*p == '\0') break;
    }
    if (*p != '{') { free(items); return false; }
    tmt_explain_item it;
    if (!parse_explain_item_object(&p, &it)) { free(items); return false; }
    if (!it.id[0] || !it.verdict[0]) { free(items); return false; }
    if (count >= 65536) {
      if (limit_exceeded_out) *limit_exceeded_out = true;
      free(items);
      return false;
    }
    if (count >= cap) {
      size_t ncap = cap ? cap * 2 : 16;
      tmt_explain_item *ni = (tmt_explain_item *)realloc(items, ncap * sizeof(*ni));
      if (!ni) {
        if (oom_out) *oom_out = true;
        free(items);
        return false;
      }
      items = ni;
      cap = ncap;
    }
    items[count++] = it;
  }
  if (count == 0) { free(items); return false; }
  *out_items = items;
  *out_count = count;
  return true;
}

static bool parse_report_results_for_explain(const char *data, size_t len,
                                             tmt_explain_item **out_items, size_t *out_count,
                                             char *err, size_t err_cap) {
  *out_items = NULL;
  *out_count = 0;
  if (!data || len == 0) {
    snprintf(err, err_cap, "empty JSON report input");
    return false;
  }
  if (memchr(data, '\0', len) != NULL) {
    snprintf(err, err_cap, "invalid JSON report (contains NUL byte)");
    return false;
  }
  const char *p = data;
  skip_json_ws(&p);
  if (*p != '{') {
    snprintf(err, err_cap, "invalid JSON report (expected JSON object)");
    return false;
  }
  p++;

  tmt_explain_item *items = NULL;
  size_t count = 0, cap = 0;
  bool found_results = false;
  bool syntax_ok = false;

  skip_json_ws(&p);
  if (*p == '}') {
    p++;
    syntax_ok = true;
  } else {
    for (;;) {
      skip_json_ws(&p);
      if (*p != '"') break;
      char key[64] = "";
      if (!read_json_quoted_strict(&p, key, sizeof(key), false)) break;
      skip_json_ws(&p);
      if (*p != ':') break;
      p++;
      skip_json_ws(&p);
      if (strcmp(key, "results") == 0) {
        if (*p != '[') {
          snprintf(err, err_cap, "invalid JSON report (\"results\" is not an array)");
          free(items);
          return false;
        }
        found_results = true;
        p++;
        skip_json_ws(&p);
        bool arr_ok = false;
        if (*p == ']') {
          p++;
          arr_ok = true;
        } else {
          for (;;) {
            tmt_explain_item it;
            if (!parse_explain_item_object(&p, &it)) break;
            if (count >= 65536) {
              snprintf(err, err_cap, "JSON report exceeds 65536 results limit");
              free(items);
              return false;
            }
            if (count >= cap) {
              size_t ncap = cap ? cap * 2 : 64;
              tmt_explain_item *ni = (tmt_explain_item *)realloc(items, ncap * sizeof(*ni));
              if (!ni) {
                snprintf(err, err_cap, "out of memory parsing JSON report");
                free(items);
                return false;
              }
              items = ni;
              cap = ncap;
            }
            items[count++] = it;
            skip_json_ws(&p);
            if (*p == ']') { p++; arr_ok = true; break; }
            if (*p != ',') break;
            p++;
          }
        }
        if (!arr_ok) break;
      } else {
        if (!skip_json_value(&p)) break;
      }
      skip_json_ws(&p);
      if (*p == '}') { p++; syntax_ok = true; break; }
      if (*p != ',') break;
      p++;
    }
  }
  if (syntax_ok) {
    skip_json_ws(&p);
    if (*p != '\0') syntax_ok = false;
  }
  if (syntax_ok && found_results) {
    *out_items = items;
    *out_count = count;
    return true;
  }
  free(items);
  items = NULL;
  count = 0;
  /* Fallback: accept single-object or multi-line JSONL output from --format jsonl */
  if (!found_results) {
    bool lim = false, oom = false;
    if (try_parse_jsonl_for_explain(data, out_items, out_count, &lim, &oom)) {
      return true;
    }
    if (lim) {
      snprintf(err, err_cap, "JSON report exceeds 65536 results limit");
      return false;
    }
    if (oom) {
      snprintf(err, err_cap, "out of memory parsing JSON report");
      return false;
    }
  }
  if (!syntax_ok) {
    snprintf(err, err_cap, "invalid JSON report (malformed JSON)");
    return false;
  }
  snprintf(err, err_cap, "invalid JSON report (missing \"results\" array)");
  return false;
}

static const char *explain_guidance(const tmt_explain_item *it) {
  if (it->infra_error) {
    return "Infrastructure or setup error occurred during trial execution. Inspect `detail` and environment/workspace configuration.";
  }
  if (strcmp(it->verdict, "proof_killed") == 0) {
    return "F* typechecker/SMT rejected this mutation; specification already protects this site.";
  }
  if (strcmp(it->verdict, "spec_gap") == 0) {
    if (it->test_timed_out) {
      return "F* proof accepted the mutant (caught by Layer 2 test timeout under --test-timeout-as-killed). Strengthen `ensures` / refinement types.";
    }
    return it->test_failed
      ? "F* proof accepted the mutant (though Layer 2 tests caught it). Strengthen `ensures` / refinement types."
      : "F* proof accepted the mutant. Strengthen `ensures` / refinement types or add a Layer 2 test.";
  }
  if (strcmp(it->verdict, "input_gap") == 0) {
    return "Both F* proof and Layer 2 tests accepted the mutant. Add a test case exercising the missing boundary witness.";
  }
  if (strcmp(it->verdict, "assertion_gap") == 0) {
    return "Runtime trace diverged at this site yet tests still passed. Add an assertion on the affected behavior.";
  }
  if (strcmp(it->verdict, "survived") == 0) {
    return "Both F* proof and Layer 2 tests accepted the mutant. Strengthen the specification or add a targeted test.";
  }
  if (strcmp(it->verdict, "unreached") == 0) {
    return "No test executed this site during baseline tracing. Add test coverage or exclude unreachable code.";
  }
  if (strcmp(it->verdict, "timeout") == 0) {
    if (it->test_timed_out || (it->proof_passed && it->test_ran)) {
      return "Layer 2 --test-cmd timed out after F* proof accepted the mutant (possible infinite loop or slow test). Increase `--timeout`, inspect the test, or pass `--test-timeout-as-killed` to classify Layer 2 timeouts as test-killed spec gaps.";
    }
    return "F* verification timed out. Increase `--timeout` / `--z3rlimit` or inspect solver performance.";
  }
  if (strcmp(it->verdict, "ignored") == 0) {
    return it->ignored_killable
      ? "Suppressed via `tmt:ignore`, but `--audit-ignores` found it is killable (consider removing the ignore)."
      : "Suppressed via `tmt:ignore`.";
  }
  return "Inspect the mutated site and decide whether to strengthen proof/tests or suppress as equivalent.";
}

int tmt_explain_from_json(const tmt_config *cfg, const char *json_data, size_t json_len,
                          const char *query, FILE *out, FILE *err_out) {
  if (!query || !query[0]) {
    if (err_out) fprintf(err_out, "error: explain requires a finding ID or FILE:LINE[:COL] query\n");
    return 1;
  }
  if (cfg && (cfg->format == TMT_FMT_SARIF || cfg->format == TMT_FMT_JSONL)) {
    if (err_out) fprintf(err_out, "error: explain supports --format text|json|markdown\n");
    return 1;
  }

  tmt_explain_item *items = NULL;
  size_t count = 0;
  char err[256] = "";
  if (!parse_report_results_for_explain(json_data, json_len, &items, &count, err, sizeof(err))) {
    if (err_out) fprintf(err_out, "error: %s\n", err);
    return 1;
  }

  /* Resolution priority: 1) exact id, 2) exact file:line:col, 3) exact file:line, 4) unique id prefix */
  size_t matched_idx = count;
  size_t match_count = 0;

  /* 1. Exact ID match */
  for (size_t i = 0; i < count; i++) {
    if (strcmp(items[i].id, query) == 0) {
      matched_idx = i;
      match_count = 1;
      break;
    }
  }

  char norm_query[TMT_MAX_PATH + 32];
  snprintf(norm_query, sizeof(norm_query), "%s", query);
  for (char *qp = norm_query; *qp; qp++) { if (*qp == '\\') *qp = '/'; }

  /* 2. Exact file:line:col match (raw exact match takes priority over slash-normalized match) */
  if (match_count == 0) {
    bool use_norm = false;
    for (size_t i = 0; i < count; i++) {
      char site_col[TMT_MAX_PATH + 32];
      snprintf(site_col, sizeof(site_col), "%s:%u:%u", items[i].file, items[i].line, items[i].column);
      if (strcmp(site_col, query) == 0) {
        if (match_count == 0) matched_idx = i;
        match_count++;
      }
    }
    if (match_count == 0) {
      use_norm = true;
      for (size_t i = 0; i < count; i++) {
        char site_col[TMT_MAX_PATH + 32];
        snprintf(site_col, sizeof(site_col), "%s:%u:%u", items[i].file, items[i].line, items[i].column);
        for (char *sp = site_col; *sp; sp++) { if (*sp == '\\') *sp = '/'; }
        if (strcmp(site_col, norm_query) == 0) {
          if (match_count == 0) matched_idx = i;
          match_count++;
        }
      }
    }
    if (match_count > 1) {
      if (err_out) {
        fprintf(err_out, "error: ambiguous location '%s' matched %zu findings; specify an exact ID:\n", query, match_count);
        size_t shown = 0;
        for (size_t i = 0; i < count && shown < 5; i++) {
          char site_col[TMT_MAX_PATH + 32];
          snprintf(site_col, sizeof(site_col), "%s:%u:%u", items[i].file, items[i].line, items[i].column);
          if (use_norm) {
            for (char *sp = site_col; *sp; sp++) { if (*sp == '\\') *sp = '/'; }
          }
          if (strcmp(site_col, use_norm ? norm_query : query) == 0) {
            fprintf(err_out, "  %s  %s  `%s` -> `%s` (%s)\n",
                    items[i].id, items[i].rule, items[i].original, items[i].replacement, items[i].verdict);
            shown++;
          }
        }
      }
      free(items);
      return 1;
    }
  }

  /* 3. Exact file:line match (raw exact match takes priority over slash-normalized match) */
  if (match_count == 0) {
    bool use_norm = false;
    for (size_t i = 0; i < count; i++) {
      char site_line[TMT_MAX_PATH + 32];
      snprintf(site_line, sizeof(site_line), "%s:%u", items[i].file, items[i].line);
      if (strcmp(site_line, query) == 0) {
        if (match_count == 0) matched_idx = i;
        match_count++;
      }
    }
    if (match_count == 0) {
      use_norm = true;
      for (size_t i = 0; i < count; i++) {
        char site_line[TMT_MAX_PATH + 32];
        snprintf(site_line, sizeof(site_line), "%s:%u", items[i].file, items[i].line);
        for (char *sp = site_line; *sp; sp++) { if (*sp == '\\') *sp = '/'; }
        if (strcmp(site_line, norm_query) == 0) {
          if (match_count == 0) matched_idx = i;
          match_count++;
        }
      }
    }
    if (match_count > 1) {
      if (err_out) {
        fprintf(err_out, "error: ambiguous location '%s' matched %zu findings; specify FILE:LINE:COL or exact ID:\n",
                query, match_count);
        size_t shown = 0;
        for (size_t i = 0; i < count && shown < 5; i++) {
          char site_line[TMT_MAX_PATH + 32];
          snprintf(site_line, sizeof(site_line), "%s:%u", items[i].file, items[i].line);
          if (use_norm) {
            for (char *sp = site_line; *sp; sp++) { if (*sp == '\\') *sp = '/'; }
          }
          if (strcmp(site_line, use_norm ? norm_query : query) == 0) {
            fprintf(err_out, "  %s  %s:%u:%u  %s  `%s` -> `%s` (%s)\n",
                    items[i].id, items[i].file, items[i].line, items[i].column,
                    items[i].rule, items[i].original, items[i].replacement, items[i].verdict);
            shown++;
          }
        }
      }
      free(items);
      return 1;
    }
  }

  /* 4. Unique ID prefix match */
  if (match_count == 0) {
    size_t qlen = strlen(query);
    for (size_t i = 0; i < count; i++) {
      if (strncmp(items[i].id, query, qlen) == 0) {
        if (match_count == 0) matched_idx = i;
        match_count++;
      }
    }
    if (match_count > 1) {
      if (err_out) {
        fprintf(err_out, "error: ambiguous ID prefix '%s' matched %zu findings:\n", query, match_count);
        size_t shown = 0;
        for (size_t i = 0; i < count && shown < 5; i++) {
          if (strncmp(items[i].id, query, qlen) == 0) {
            fprintf(err_out, "  %s  %s:%u:%u  %s\n",
                    items[i].id, items[i].file, items[i].line, items[i].column, items[i].verdict);
            shown++;
          }
        }
      }
      free(items);
      return 1;
    }
  }

  if (match_count == 0 || matched_idx >= count) {
    if (err_out) fprintf(err_out, "error: no finding matching '%s' in report (%zu results searched)\n", query, count);
    free(items);
    return 1;
  }

  const tmt_explain_item *it = &items[matched_idx];
  const char *source_line = it->source_line;
  char ignore_hint[160];
  format_ignore_hint(it->rule, it->column, it->replacement, ignore_hint, sizeof(ignore_hint));
  const char *guidance = explain_guidance(it);

  tmt_format fmt = cfg ? cfg->format : TMT_FMT_TEXT;
  if (fmt == TMT_FMT_JSON) {
    fprintf(out, "{\n  \"id\": ");
    json_escape(out, it->id);
    fprintf(out, ",\n  \"verdict\": ");
    json_escape(out, it->verdict);
    fprintf(out, ",\n  \"file\": ");
    json_escape(out, it->file);
    fprintf(out, ",\n  \"line\": %u,\n  \"column\": %u,\n  \"rule\": ", it->line, it->column);
    json_escape(out, it->rule);
    fprintf(out, ",\n  \"original\": ");
    json_escape(out, it->original);
    fprintf(out, ",\n  \"replacement\": ");
    json_escape(out, it->replacement);
    if (it->enclosing_fn[0]) {
      fprintf(out, ",\n  \"enclosingFn\": ");
      json_escape(out, it->enclosing_fn);
    }
    if (source_line[0]) {
      fprintf(out, ",\n  \"sourceLine\": ");
      json_escape(out, source_line);
    }
    fprintf(out, ",\n  \"proofPassed\": %s,\n  \"testRan\": %s,\n  \"testFailed\": %s,\n  \"suppressed\": %s,\n  \"durationMs\": %.2f",
            it->proof_passed ? "true" : "false",
            it->test_ran ? "true" : "false",
            it->test_failed ? "true" : "false",
            it->suppressed ? "true" : "false",
            it->duration_ms);
    if (it->test_timed_out) {
      fprintf(out, ",\n  \"testTimedOut\": true");
    }
    if (it->evidence[0]) {
      fprintf(out, ",\n  \"evidence\": ");
      json_escape(out, it->evidence);
    }
    if (it->has_prior_killed && it->prior_verdict[0]) {
      fprintf(out, ",\n  \"priorKilled\": {\"verdict\": ");
      json_escape(out, it->prior_verdict);
      if (it->has_prior_proof_passed) {
        fprintf(out, ", \"proofPassed\": %s", it->prior_proof_passed ? "true" : "false");
      }
      if (it->has_prior_test_ran) {
        fprintf(out, ", \"testRan\": %s", it->prior_test_ran ? "true" : "false");
      }
      if (it->has_prior_test_failed) {
        fprintf(out, ", \"testFailed\": %s", it->prior_test_failed ? "true" : "false");
      }
      fputc('}', out);
    }
    if (it->prior_disagreed) {
      fprintf(out, ",\n  \"priorDisagreed\": true");
    }
    if (it->has_witness) {
      fprintf(out, ",\n  \"witness\": %lld", (long long)it->witness);
    }
    if (it->has_threshold) {
      fprintf(out, ",\n  \"synthesizedThreshold\": %lld", (long long)it->threshold);
    }
    if (it->detail[0]) {
      fprintf(out, ",\n  \"detail\": ");
      json_escape(out, it->detail);
    }
    fprintf(out, ",\n  \"guidance\": ");
    json_escape(out, guidance);
    fprintf(out, ",\n  \"ignoreDirective\": ");
    json_escape(out, ignore_hint);
    fprintf(out, "\n}\n");
  } else if (fmt == TMT_FMT_MARKDOWN) {
    fputs("# Finding ", out);
    md_code_span(out, it->id);
    fputs("\n\n- **Verdict:** ", out);
    md_code_span(out, it->verdict);
    fprintf(out, "%s\n", it->suppressed ? " (suppressed by baseline)" : "");
    char loc_buf[TMT_MAX_PATH + 32];
    format_loc(it->file, it->line, it->column, loc_buf, sizeof(loc_buf));
    fputs("- **Location:** ", out);
    md_code_span(out, loc_buf);
    if (it->enclosing_fn[0]) {
      fputs(" in ", out);
      md_code_span(out, it->enclosing_fn);
    }
    fputs("\n- **Rule:** ", out);
    md_code_span(out, it->rule);
    fputs("\n- **Mutation:** ", out);
    md_code_span(out, it->original);
    fputs(" -> ", out);
    md_code_span(out, it->replacement);
    fputc('\n', out);
    if (source_line[0]) {
      fputs("- **Source:** ", out);
      md_code_span(out, source_line);
      fputc('\n', out);
    }
    fprintf(out, "- **Proof passed:** `%s` | **Test ran:** `%s` | **Test failed:** `%s`%s | **Duration:** %.1fms\n",
            it->proof_passed ? "true" : "false",
            it->test_ran ? "true" : "false",
            it->test_failed ? "true" : "false",
            it->test_timed_out ? " | **Test timed out:** `true`" : "",
            it->duration_ms);
    if (it->evidence[0]) {
      fputs("- **Evidence:** ", out);
      md_code_span(out, it->evidence);
      fputc('\n', out);
    }
    if (it->prior_disagreed && it->has_prior_killed && it->prior_verdict[0]) {
      fputs("- **Prior report:** killed (", out);
      md_code_span(out, it->prior_verdict);
      fputs(") (disagreed with current runner)\n", out);
    }
    if (it->has_witness) fprintf(out, "- **Missing witness input:** `%lld`\n", (long long)it->witness);
    if (it->has_threshold) fprintf(out, "- **Synthesized threshold:** `%lld`\n", (long long)it->threshold);
    if (it->detail[0]) {
      fputs("- **Detail:** ", out);
      md_escape_text(out, it->detail);
      fputc('\n', out);
    }
    fprintf(out, "- **Next step:** %s\n", guidance);
    fputs("- **Suppress if equivalent:** ", out);
    md_code_span(out, ignore_hint);
    fputc('\n', out);
  } else {
    fprintf(out, "Finding:   %s\n", it->id);
    fprintf(out, "Verdict:   %s%s\n", it->verdict, it->suppressed ? " (suppressed by baseline)" : "");
    char loc_buf[TMT_MAX_PATH + 32];
    format_loc(it->file, it->line, it->column, loc_buf, sizeof(loc_buf));
    fprintf(out, "Location:  %s", loc_buf);
    if (it->enclosing_fn[0]) fprintf(out, "  (fn %s)", it->enclosing_fn);
    fprintf(out, "\n");
    fprintf(out, "Rule:      %s\n", it->rule);
    fprintf(out, "Mutation:  `%s` -> `%s`\n", it->original, it->replacement);
    if (source_line[0]) {
      fprintf(out, "Source:    %s\n", source_line);
    }
    fprintf(out, "Oracle:    proofPassed=%s, testRan=%s, testFailed=%s%s (%.1fms)\n",
            it->proof_passed ? "true" : "false",
            it->test_ran ? "true" : "false",
            it->test_failed ? "true" : "false",
            it->test_timed_out ? ", testTimedOut=true" : "",
            it->duration_ms);
    if (it->evidence[0]) fprintf(out, "Evidence:  %s\n", it->evidence);
    if (it->prior_disagreed && it->has_prior_killed && it->prior_verdict[0]) {
      fprintf(out, "Prior:     killed (%s) (disagreed with current runner)\n", it->prior_verdict);
    }
    if (it->has_witness) fprintf(out, "Witness:   %lld\n", (long long)it->witness);
    if (it->has_threshold) fprintf(out, "Threshold: %lld\n", (long long)it->threshold);
    if (it->detail[0]) {
      fputs("Detail:    ", out);
      emit_sanitized_text(out, it->detail);
      fputc('\n', out);
    }
    fprintf(out, "Guidance:  %s\n", guidance);
    fprintf(out, "Ignore:    %s\n", ignore_hint);
  }

  free(items);
  return 0;
}
