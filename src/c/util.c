#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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
  fclose(fp);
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
  if (tmp[len - 1] == '/' && len > 1) tmp[len - 1] = '\0';
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
      *p = '/';
    }
  }
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
  return true;
}

bool tmt_copy_file(const char *src, const char *dst) {
  size_t len = 0;
  char *data = tmt_read_file(src, &len);
  if (!data) return false;
  bool ok = tmt_write_file(dst, data, len);
  free(data);
  return ok;
}

void tmt_rm_rf(const char *path) {
  if (!path || !path[0] || strcmp(path, "/") == 0) return;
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
}

double tmt_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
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
    default: return "unknown-rule/v1";
  }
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

bool tmt_compute_replacement(const TmtPulseTypes_candidate *c,
                             const char *src, size_t src_len,
                             char *orig_out, size_t orig_cap,
                             char *repl_out, size_t repl_cap) {
  if (!c || !src || c->edit.first >= c->edit.last || c->edit.last > src_len) return false;
  size_t olen = (size_t)(c->edit.last - c->edit.first);
  if (olen >= orig_cap) olen = orig_cap - 1;
  memcpy(orig_out, src + c->edit.first, olen);
  orig_out[olen] = '\0';

  if (c->rule_id == 1 || c->rule_id == 6 || c->rule_id == 8) {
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
      default: return false;
    }
    snprintf(repl_out, repl_cap, "%s", rep);
    return true;
  }

  if (c->rule_id == 2 || c->rule_id == 3) {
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

  if (c->rule_id == 7) {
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
    if (c->repl_kind == 19) {
      /* Decrement: skip 0 for unsigned literals */
      if (val == 0) return false;
      snprintf(repl_out, repl_cap, "%llu%s", (unsigned long long)(val - 1), suffix);
      return true;
    } else if (c->repl_kind == 20) {
      /* Increment: avoid u8 overflow at 255uy */
      if (strcmp(suffix, "uy") == 0 && val >= 255) return false;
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

int tmt_run_cmd_timeout(char *const argv[], const char *cwd,
                        uint32_t timeout_sec, bool *timed_out,
                        char *err_buf, size_t err_cap) {
  if (timed_out) *timed_out = false;
  if (err_buf && err_cap > 0) err_buf[0] = '\0';

  int err_pipe[2] = {-1, -1};
  if (err_buf && err_cap > 0) {
    if (pipe(err_pipe) != 0) { err_pipe[0] = err_pipe[1] = -1; }
  }

  pid_t pid = fork();
  if (pid < 0) {
    if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
    return -1;
  }
  if (pid == 0) {
    /* New process group so timeout kills both fstar.exe and child z3 */
    setpgid(0, 0);
    if (cwd && cwd[0]) {
      if (chdir(cwd) != 0) _exit(127);
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      if (err_pipe[1] >= 0) {
        dup2(err_pipe[1], STDERR_FILENO);
      } else {
        dup2(devnull, STDERR_FILENO);
      }
      close(devnull);
    }
    if (err_pipe[0] >= 0) close(err_pipe[0]);
    if (err_pipe[1] >= 0) close(err_pipe[1]);
    execvp(argv[0], argv);
    _exit(127);
  }

  /* Parent */
  setpgid(pid, pid);
  if (err_pipe[1] >= 0) close(err_pipe[1]);
  if (err_pipe[0] >= 0) {
    int flags = fcntl(err_pipe[0], F_GETFL, 0);
    fcntl(err_pipe[0], F_SETFL, flags | O_NONBLOCK);
  }

  double deadline = tmt_now_ms() + (double)timeout_sec * 1000.0;
  int status = 0;
  size_t err_used = 0;
  char discard[256];

  for (;;) {
    if (err_pipe[0] >= 0) {
      for (;;) {
        if (err_used + 1 < err_cap) {
          ssize_t r = read(err_pipe[0], err_buf + err_used, err_cap - 1 - err_used);
          if (r > 0) {
            err_used += (size_t)r;
            err_buf[err_used] = '\0';
            continue;
          }
        } else {
          ssize_t r = read(err_pipe[0], discard, sizeof(discard));
          if (r > 0) continue;
        }
        break;
      }
    }
    pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) break;
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (timeout_sec > 0 && tmt_now_ms() >= deadline) {
      if (timed_out) *timed_out = true;
      kill(-pid, SIGTERM);
      struct timespec ts = {0, 50000000}; /* 50ms */
      nanosleep(&ts, NULL);
      /* Unconditionally SIGKILL entire process group so grandchildren (e.g. z3) cannot survive */
      kill(-pid, SIGKILL);
      waitpid(pid, &status, 0);
      break;
    }
    struct timespec ts = {0, 10000000}; /* 10ms */
    nanosleep(&ts, NULL);
  }

  if (err_pipe[0] >= 0) {
    for (;;) {
      if (err_used + 1 < err_cap) {
        ssize_t r = read(err_pipe[0], err_buf + err_used, err_cap - 1 - err_used);
        if (r > 0) {
          err_used += (size_t)r;
          err_buf[err_used] = '\0';
          continue;
        }
      } else {
        ssize_t r = read(err_pipe[0], discard, sizeof(discard));
        if (r > 0) continue;
      }
      break;
    }
    close(err_pipe[0]);
  }

  if (timed_out && *timed_out) return 124;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
}

int tmt_run_shell_timeout(const char *cmd, const char *cwd,
                          const char *extra_env_key, const char *extra_env_val,
                          uint32_t timeout_sec, bool *timed_out) {
  if (timed_out) *timed_out = false;
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    setpgid(0, 0);
    if (cwd && cwd[0]) {
      if (chdir(cwd) != 0) _exit(127);
    }
    if (extra_env_key && extra_env_key[0] && extra_env_val) {
      setenv(extra_env_key, extra_env_val, 1);
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
  }

  setpgid(pid, pid);
  double deadline = tmt_now_ms() + (double)timeout_sec * 1000.0;
  int status = 0;
  for (;;) {
    pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) break;
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (timeout_sec > 0 && tmt_now_ms() >= deadline) {
      if (timed_out) *timed_out = true;
      kill(-pid, SIGTERM);
      struct timespec ts = {0, 50000000};
      nanosleep(&ts, NULL);
      kill(-pid, SIGKILL);
      waitpid(pid, &status, 0);
      break;
    }
    struct timespec ts = {0, 10000000};
    nanosleep(&ts, NULL);
  }
  if (timed_out && *timed_out) return 124;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
}

static bool ends_with(const char *s, const char *suffix) {
  size_t sl = strlen(s), sufl = strlen(suffix);
  return sl >= sufl && strcmp(s + sl - sufl, suffix) == 0;
}

bool tmt_collect_fst_files(const char *path, char files[][TMT_MAX_PATH],
                           uint32_t *count, uint32_t max_files) {
  struct stat st;
  if (stat(path, &st) != 0) return false;
  if (S_ISREG(st.st_mode)) {
    if (ends_with(path, ".fst") && *count < max_files) {
      snprintf(files[*count], TMT_MAX_PATH, "%s", path);
      (*count)++;
    }
    return true;
  }
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path);
    if (!d) return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.') continue;
      if (strcmp(ent->d_name, "build") == 0 || strcmp(ent->d_name, "docs.local") == 0 ||
          strcmp(ent->d_name, "node_modules") == 0) continue;
      char child[TMT_MAX_PATH];
      snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
      tmt_collect_fst_files(child, files, count, max_files);
    }
    closedir(d);
    return true;
  }
  return false;
}
