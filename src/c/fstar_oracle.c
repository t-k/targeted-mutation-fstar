#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#ifdef __APPLE__
#include <sys/clonefile.h>
#endif
#include <fcntl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int split_extra_args(const char *s, char *storage, size_t storage_cap,
                            char **out, int max_out) {
  if (!s || !s[0]) return 0;
  size_t len = strlen(s);
  if (len >= storage_cap) return -1;
  memcpy(storage, s, len);
  storage[len] = '\0';

  int count = 0;
  char *p = storage;
  while (*p) {
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) break;
    if (count == max_out) return -1;
    out[count++] = p;
    while (*p && !isspace((unsigned char)*p)) p++;
    if (*p) *p++ = '\0';
  }
  return count;
}

static const char *base_name(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

static void dir_name_copy(const char *path, char *out, size_t cap) {
  const char *slash = strrchr(path, '/');
#ifdef _WIN32
  const char *backslash = strrchr(path, '\\');
  if (backslash && (!slash || backslash > slash)) slash = backslash;
#endif
  if (!slash) {
    snprintf(out, cap, ".");
  } else if (slash == path) {
    snprintf(out, cap, "/");
  } else {
    size_t n = (size_t)(slash - path);
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
  }
}

static const char *resolve_abs_path(const char *path, char *buf, size_t cap) {
#ifdef _WIN32
  return _fullpath(buf, path, cap) ? buf : path;
#else
  (void)cap;
  return realpath(path, buf) ? buf : path;
#endif
}

static bool add_unique_include(tmt_config *cfg, const char *dir) {
  char rp[PATH_MAX];
  const char *norm = resolve_abs_path(dir, rp, sizeof(rp));
  if (!dir[0]) return false;
#ifndef _WIN32
  char absolute[TMT_MAX_PATH];
  if (norm[0] != '/') {
    int n = snprintf(absolute, sizeof(absolute), "%s/%s", cfg->work_root, dir);
    if (n < 0 || (size_t)n >= sizeof(absolute)) return false;
    norm = absolute;
  }
#else
  if (norm == dir) return false;
#endif
  if (strlen(norm) >= TMT_MAX_PATH) return false;
  for (uint32_t i = 0; i < cfg->proof_dir_count; i++) {
    if (!strcmp(cfg->proof_dirs[i], norm)) return true;
  }
  if (cfg->proof_dir_count >= TMT_MAX_PROOF_DIRS) return false;
  strcpy(cfg->proof_dirs[cfg->proof_dir_count++], norm);
  return true;
}

/* Resolve relative arguments once, before any child changes its working directory. */
bool tmt_fstar_prepare(tmt_config *cfg, char *err, size_t err_cap) {
  char *args[32];
  int count = split_extra_args(cfg->fstar_args, cfg->extra_storage, sizeof(cfg->extra_storage), args, 32);
  if (count < 0) {
    snprintf(err, err_cap, "F* argument limit exceeded (32 extra arguments)");
    return false;
  }
  cfg->proof_dir_count = 0;
  cfg->extra_argc = 0;
  for (uint32_t i = 0; i < cfg->include_count; i++) {
    if (!add_unique_include(cfg, cfg->includes[i])) goto invalid;
  }
  for (uint32_t i = 0; i < cfg->source_count; i++) {
    char dir[TMT_MAX_PATH];
    dir_name_copy(cfg->source_files[i], dir, sizeof(dir));
    if (!add_unique_include(cfg, dir)) goto invalid;
  }

  for (int i = 0; i < count; i++) {
    const char *inc;
    if (!strcmp(args[i], "--include")) {
      if (++i == count) goto invalid;
      inc = args[i];
    } else if (!strncmp(args[i], "--include=", 10)) {
      inc = args[i] + 10;
    } else if (!strcmp(args[i], "--z3exe") || !strncmp(args[i], "--z3exe=", 8) ||
               !strcmp(args[i], "--smt") || !strncmp(args[i], "--smt=", 6)) {
      char *option = args[i][2] == 's' ? "--smt" : "--z3exe";
      const char *value = args[i] + strlen(option);
      if (*value) value++;
      else {
        if (++i == count) goto invalid;
        value = args[i];
      }
      if (!*value || cfg->extra_argc > 30) goto invalid;
      cfg->extra_argv[cfg->extra_argc++] = option;
      char *path = cfg->extra_paths[cfg->extra_argc];
      if (strchr(value, '/') || strchr(value, '\\')) {
        char resolved[PATH_MAX];
        const char *absolute = resolve_abs_path(value, resolved, sizeof(resolved));
        if (absolute == value || strlen(absolute) >= TMT_MAX_PATH) {
          snprintf(err, err_cap, "cannot resolve %s '%s'", option, value);
          return false;
        }
        value = strcpy(path, absolute);
      }
      cfg->extra_argv[cfg->extra_argc++] = (char *)value;
      continue;
    } else {
      if (cfg->extra_argc == 32) goto invalid;
      cfg->extra_argv[cfg->extra_argc++] = args[i];
      continue;
    }
    if (!add_unique_include(cfg, inc)) goto invalid;
  }
  return true;
invalid:
  snprintf(err, err_cap, "invalid F* include directory or solver argument");
  return false;
}

#ifndef _WIN32
static bool is_under_any_dir(const char *path, const char dirs[][TMT_MAX_PATH], uint32_t dir_count,
                             const char *work_root) {
  char rp[PATH_MAX];
  const char *norm = resolve_abs_path(path, rp, sizeof(rp));
  /* F* also searches the invocation directory as a flat root. */
  char parent[TMT_MAX_PATH];
  dir_name_copy(norm, parent, sizeof(parent));
  if (!strcmp(parent, work_root)) return true;
  for (uint32_t i = 0; i < dir_count; i++) {
    size_t dl = strlen(dirs[i]);
    if (strncmp(norm, dirs[i], dl) == 0 && (norm[dl] == '/' || norm[dl] == '\\' || norm[dl] == '\0')) return true;
  }
  return false;
}

#endif

static bool ends_with_str(const char *s, const char *suf) {
  size_t sl = strlen(s), sufl = strlen(suf);
  return sl >= sufl && strcmp(s + sl - sufl, suf) == 0;
}

static bool usable_checked_file(const char *dir, const char *name) {
  if (name[0] == '.' || !ends_with_str(name, ".checked")) return false;
  char path[TMT_MAX_PATH];
  int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
  if (n < 0 || (size_t)n >= sizeof(path) || !tmt_file_exists(path)) return false;
  FILE *file = fopen(path, "rb");
  if (!file) return false;
  bool nonempty = fgetc(file) != EOF;
  fclose(file);
  return nonempty;
}

bool tmt_fstar_cache_available(const char *dir) {
  bool found = false;
#ifdef _WIN32
  char pattern[TMT_MAX_PATH];
  int n = snprintf(pattern, sizeof(pattern), "%s\\*", dir);
  if (n < 0 || (size_t)n >= sizeof(pattern)) return false;
  WIN32_FIND_DATAA entry;
  HANDLE handle = FindFirstFileA(pattern, &entry);
  if (handle == INVALID_HANDLE_VALUE) return false;
  do {
    found = usable_checked_file(dir, entry.cFileName);
  } while (!found && FindNextFileA(handle, &entry));
  FindClose(handle);
#else
  DIR *d = opendir(dir);
  if (!d) return false;
  struct dirent *entry;
  while (!found && (entry = readdir(d)) != NULL) {
    found = usable_checked_file(dir, entry->d_name);
  }
  closedir(d);
#endif
  return found;
}

void tmt_dep_graph_free(tmt_dep_graph *g) {
  if (!g) return;
  free(g->nodes);
  g->nodes = NULL;
  g->count = 0;
}

#ifndef _WIN32
#define DEP_OUTPUT_CAP (16u * 1024u * 1024u)
static bool append_dep_out(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
  if (!*buf || *len + n >= DEP_OUTPUT_CAP) return false;
  if (*len + n + 1 > *cap) {
    size_t ncap = *cap;
    while (ncap < *len + n + 1) {
      ncap *= 2;
      if (ncap > DEP_OUTPUT_CAP) ncap = DEP_OUTPUT_CAP;
    }
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
  }
  memcpy(*buf + *len, data, n);
  *len += n;
  (*buf)[*len] = '\0';
  return true;
}

static void terminate_dep_pgroup(pid_t pid, uint32_t kill_grace_sec, int *status_out, bool *leader_exited) {
  kill(-pid, SIGTERM);
  double grace_end = tmt_now_ms() + (double)kill_grace_sec * 1000.0;
  bool group_alive = true;
  while (tmt_now_ms() < grace_end) {
    if (!*leader_exited) {
      pid_t wp = waitpid(pid, status_out, WNOHANG);
      if (wp == pid || (wp < 0 && errno != EINTR)) *leader_exited = true;
    }
    if (*leader_exited && kill(-pid, 0) != 0 && errno == ESRCH) {
      group_alive = false;
      break;
    }
    struct timespec ts = {0, 10000000};
    nanosleep(&ts, NULL);
  }
  if (group_alive || !*leader_exited) {
    kill(-pid, SIGKILL);
    if (!*leader_exited) {
      while (waitpid(pid, status_out, 0) < 0 && errno == EINTR) {}
      *leader_exited = true;
    }
  }
}
#endif

/* Zero means --dep is unavailable. Only capacity failures may fall back
   to input order. UINT32_MAX denotes a malformed graph or an I/O error. */
#define DEP_LIMIT (UINT32_MAX - 1)
static uint32_t collect_topo_deps(const tmt_config *cfg,
                                  char target_files[][TMT_MAX_PATH], uint32_t target_count,
                                  const char inc_dirs[][TMT_MAX_PATH], uint32_t inc_count,
                                  char ordered[][TMT_MAX_PATH], uint32_t max_ordered,
                                  tmt_dep_graph *out_graph,
                                  int *abnormal_kind_out,
                                  char *err_out, size_t err_cap) {
  if (out_graph) { out_graph->nodes = NULL; out_graph->count = 0; }
  if (abnormal_kind_out) *abnormal_kind_out = 0;
  if (err_out && err_cap > 0) err_out[0] = '\0';
#ifdef _WIN32
  (void)cfg; (void)target_files; (void)target_count; (void)inc_dirs; (void)inc_count;
  (void)ordered; (void)max_ordered;
  return 0;
#else
  int pfd[2];
  int efd[2];
  if (pipe(pfd) != 0) return 0;
  if (pipe(efd) != 0) {
    close(pfd[0]); close(pfd[1]);
    return 0;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]); close(pfd[1]);
    close(efd[0]); close(efd[1]);
    return 0;
  }
  if (pid == 0) {
    setpgid(0, 0);
    close(pfd[0]);
    close(efd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    dup2(efd[1], STDERR_FILENO);
    close(pfd[1]);
    close(efd[1]);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      close(devnull);
    }
    char **argv = calloc(4 + 2 * inc_count + target_count, sizeof(*argv));
    if (!argv) _exit(127);
    int argc = 0;
    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--dep";
    argv[argc++] = "full";
    for (uint32_t i = 0; i < inc_count; i++) {
      argv[argc++] = "--include";
      argv[argc++] = (char *)inc_dirs[i];
    }
    for (uint32_t i = 0; i < target_count; i++) {
      argv[argc++] = target_files[i];
    }
    argv[argc] = NULL;
    execvp(argv[0], argv);
    _exit(127);
  }
  setpgid(pid, pid);
  close(pfd[1]);
  close(efd[1]);
  fcntl(pfd[0], F_SETFL, O_NONBLOCK);
  fcntl(efd[0], F_SETFL, O_NONBLOCK);

  uint32_t base_to = cfg->baseline_timeout_sec > 0 ? cfg->baseline_timeout_sec : (cfg->timeout_sec * 6);
  if (base_to == 0) base_to = 60;
  double deadline = tmt_now_ms() + (double)base_to * 1000.0;

  size_t out_buf_cap = 16384;
  size_t out_buf_len = 0;
  char *out_buf = (char *)malloc(out_buf_cap);
  if (out_buf) out_buf[0] = '\0';
  char dep_err[512] = "";
  size_t dep_err_len = 0;
  bool timed_out = false;
  bool out_overflow = (out_buf == NULL);
  bool output_limit = false;
  bool stdout_eof = false;
  int status = 0;
  bool exited = false;

  for (;;) {
    char tmp[4096];
    ssize_t r;
    int chunks = 0;
    while (!stdout_eof && chunks < 16) {
      r = read(pfd[0], tmp, sizeof(tmp));
      if (r > 0) {
        chunks++;
        if (!out_overflow && !append_dep_out(&out_buf, &out_buf_len, &out_buf_cap, tmp, (size_t)r)) {
          output_limit = out_buf_len + (size_t)r >= DEP_OUTPUT_CAP;
          out_overflow = true;
        }
      } else if (r == 0) {
        stdout_eof = true;
        break;
      } else {
        break;
      }
    }
    chunks = 0;
    while (chunks < 16 && (r = read(efd[0], tmp, sizeof(tmp))) > 0) {
      chunks++;
      if (dep_err_len + 1 < sizeof(dep_err)) {
        size_t cp = (size_t)r;
        if (dep_err_len + cp >= sizeof(dep_err)) cp = sizeof(dep_err) - 1 - dep_err_len;
        memcpy(dep_err + dep_err_len, tmp, cp);
        dep_err_len += cp;
        dep_err[dep_err_len] = '\0';
      }
    }

    if (out_overflow) {
      terminate_dep_pgroup(pid, 0, &status, &exited);
      close(pfd[0]);
      close(efd[0]);
      free(out_buf);
      if (err_out && err_cap > 0) {
        snprintf(err_out, err_cap, "%s", output_limit ? "fstar.exe --dep full output exceeded 16 MiB limit" :
                 "out of memory reading fstar.exe --dep full output");
      }
      return output_limit ? DEP_LIMIT : UINT32_MAX;
    }

    if (g_tmt_interrupted != 0) {
      terminate_dep_pgroup(pid, 0, &status, &exited);
      close(pfd[0]);
      close(efd[0]);
      free(out_buf);
      return 0;
    }

    if (!exited) {
      pid_t wp = waitpid(pid, &status, WNOHANG);
      if (wp == pid) {
        exited = true;
      } else if (wp < 0 && errno != EINTR) {
        exited = true;
      }
    }

    if (exited) {
      /* Drain remaining stdout/stderr until EOF or deadline */
      int drain_rounds = 0;
      while (!stdout_eof && drain_rounds < 256 && tmt_now_ms() < deadline && g_tmt_interrupted == 0) {
        r = read(pfd[0], tmp, sizeof(tmp));
        if (r > 0) {
          if (!append_dep_out(&out_buf, &out_buf_len, &out_buf_cap, tmp, (size_t)r)) {
            output_limit = out_buf_len + (size_t)r >= DEP_OUTPUT_CAP;
            out_overflow = true;
            break;
          }
          drain_rounds++;
          continue;
        } else if (r == 0) {
          stdout_eof = true;
          break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
          struct timespec ts = {0, 2000000};
          nanosleep(&ts, NULL);
          drain_rounds++;
        } else {
          break;
        }
      }
      for (int er = 0; er < 16; er++) {
        r = read(efd[0], tmp, sizeof(tmp));
        if (r <= 0) break;
        if (dep_err_len + 1 < sizeof(dep_err)) {
          size_t cp = (size_t)r;
          if (dep_err_len + cp >= sizeof(dep_err)) cp = sizeof(dep_err) - 1 - dep_err_len;
          memcpy(dep_err + dep_err_len, tmp, cp);
          dep_err_len += cp;
          dep_err[dep_err_len] = '\0';
        }
      }
      break;
    }

    if (tmt_now_ms() >= deadline) {
      timed_out = true;
      terminate_dep_pgroup(pid, cfg->kill_grace_sec, &status, &exited);
      break;
    }

    struct timespec ts = {0, 5000000};
    nanosleep(&ts, NULL);
  }
  close(pfd[0]);
  close(efd[0]);

  if (out_overflow) {
    if (err_out && err_cap > 0) {
      snprintf(err_out, err_cap, "%s", output_limit ? "fstar.exe --dep full output exceeded 16 MiB limit" :
                 "out of memory reading fstar.exe --dep full output");
    }
    free(out_buf);
    return output_limit ? DEP_LIMIT : UINT32_MAX;
  }
  if (!timed_out && g_tmt_interrupted == 0 && !stdout_eof && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    terminate_dep_pgroup(pid, 0, &status, &exited);
    if (err_out && err_cap > 0) {
      snprintf(err_out, err_cap, "fstar.exe --dep full stdout was incomplete before EOF");
    }
    free(out_buf);
    return UINT32_MAX;
  }

  if (timed_out) {
    if (abnormal_kind_out) *abnormal_kind_out = 1;
    if (err_out && err_cap > 0) {
      snprintf(err_out, err_cap,
               "F* dependency graph (fstar.exe --dep full) timed out after %us (increase with --baseline-timeout SEC)",
               base_to);
      tmt_utf8_truncate_inplace(err_out, err_cap - 1);
    }
    free(out_buf);
    return 0;
  }
  if (g_tmt_interrupted != 0) {
    free(out_buf);
    return 0;
  }
  if (WIFSIGNALED(status)) {
    if (abnormal_kind_out) *abnormal_kind_out = 2;
    if (err_out && err_cap > 0) {
      snprintf(err_out, err_cap,
               "F* dependency graph (fstar.exe --dep full) killed by signal %d",
               WTERMSIG(status));
    }
    free(out_buf);
    return 0;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    if (abnormal_kind_out && (!WIFEXITED(status) || WEXITSTATUS(status) >= 126)) *abnormal_kind_out = 2;
    if (err_out && err_cap > 0) {
      char excerpt[208] = "";
      tmt_extract_stderr_excerpt(dep_err, excerpt, sizeof(excerpt));
      int ec = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      if (excerpt[0]) {
        snprintf(err_out, err_cap,
                 "fstar.exe --dep full failed (exit %d): %s", ec, excerpt);
      } else {
        snprintf(err_out, err_cap,
                 "fstar.exe --dep full failed (exit %d)", ec);
      }
      tmt_utf8_truncate_inplace(err_out, err_cap - 1);
    }
    free(out_buf);
    return 0;
  }

  tmt_dep_node *nodes = calloc(TMT_MAX_DEP_NODES, sizeof(*nodes));
  uint32_t node_count = 0;
  const char *error = NULL;
  uint32_t failure = UINT32_MAX;
  if (!nodes) {
    error = "out of memory allocating nodes";
    goto invalid;
  }
  if (out_buf && out_buf_len > 0) {
    uint32_t cur_mod_idx = UINT32_MAX;
    bool in_continuation = false;
    char *cursor = out_buf;
    char *buf_end = out_buf + out_buf_len;
    while (cursor < buf_end) {
      char *nl = (char *)memchr(cursor, '\n', (size_t)(buf_end - cursor));
      char *line = cursor;
      if (nl) {
        *nl = '\0';
        cursor = nl + 1;
      } else {
        cursor = buf_end;
      }

      /* Detect trailing backslash continuation before mutating line */
      size_t llen = strlen(line);
      while (llen > 0 && (line[llen - 1] == '\n' || line[llen - 1] == '\r' ||
                          line[llen - 1] == ' ' || line[llen - 1] == '\t')) {
        line[--llen] = '\0';
      }
      bool next_cont = (llen > 0 && line[llen - 1] == '\\');
      if (next_cont) line[--llen] = '\0';

      char *p = NULL;
      if (!in_continuation) {
        cur_mod_idx = UINT32_MAX;
        char *colon = strchr(line, ':');
        if (!colon) {
          in_continuation = next_cont;
          continue;
        }
        *colon = '\0';
        char *lhs = line;
        while (*lhs && isspace((unsigned char)*lhs)) lhs++;
        char *lhs_end = lhs + strlen(lhs);
        while (lhs_end > lhs && isspace((unsigned char)lhs_end[-1])) *--lhs_end = '\0';
        if (ends_with_str(lhs, ".fst.checked") || ends_with_str(lhs, ".fsti.checked")) {
          char mod_fst[TMT_MAX_PATH];
          size_t mlen = strlen(lhs) - 8;
          if (mlen >= sizeof(mod_fst)) goto path_limit;
          memcpy(mod_fst, lhs, mlen);
          mod_fst[mlen] = '\0';
          if (tmt_file_exists(mod_fst) && is_under_any_dir(mod_fst, inc_dirs, inc_count, cfg->work_root)) {
            char rp[PATH_MAX];
            const char *norm_mod = resolve_abs_path(mod_fst, rp, sizeof(rp));
            uint32_t mod_idx = UINT32_MAX;
            for (uint32_t i = 0; i < node_count; i++) {
              if (strcmp(nodes[i].path, norm_mod) == 0) { mod_idx = i; break; }
            }
            if (mod_idx == UINT32_MAX) {
              if (node_count == TMT_MAX_DEP_NODES) goto node_limit;
              if (strlen(norm_mod) >= TMT_MAX_PATH) goto path_limit;
              mod_idx = node_count++;
              snprintf(nodes[mod_idx].path, TMT_MAX_PATH, "%s", norm_mod);
            }
            nodes[mod_idx].has_rule = true;
            cur_mod_idx = mod_idx;
          }
        }
        p = colon + 1;
      } else {
        p = line;
      }

      if (cur_mod_idx != UINT32_MAX && p) {
        while (*p) {
          while (*p && isspace((unsigned char)*p)) p++;
          if (!*p) break;
          char *tok = p;
          while (*p && !isspace((unsigned char)*p)) p++;
          if (*p) *p++ = '\0';
          if (!ends_with_str(tok, ".fst.checked") && !ends_with_str(tok, ".fsti.checked")) continue;
          size_t tlen = strlen(tok) - 8;
          if (tlen >= TMT_MAX_PATH) goto path_limit;
          char dep_fst[TMT_MAX_PATH];
          memcpy(dep_fst, tok, tlen);
          dep_fst[tlen] = '\0';
          if (!tmt_file_exists(dep_fst) || !is_under_any_dir(dep_fst, inc_dirs, inc_count, cfg->work_root)) continue;
          char drp[PATH_MAX];
          const char *norm_dep = resolve_abs_path(dep_fst, drp, sizeof(drp));
          if (strcmp(norm_dep, nodes[cur_mod_idx].path) == 0) continue;

          uint32_t dep_idx = UINT32_MAX;
          for (uint32_t i = 0; i < node_count; i++) {
            if (strcmp(nodes[i].path, norm_dep) == 0) { dep_idx = i; break; }
          }
          if (dep_idx == UINT32_MAX) {
            if (node_count == TMT_MAX_DEP_NODES) goto node_limit;
            if (strlen(norm_dep) >= TMT_MAX_PATH) goto path_limit;
            dep_idx = node_count++;
            snprintf(nodes[dep_idx].path, TMT_MAX_PATH, "%s", norm_dep);
          }
          tmt_dep_node *mod = &nodes[cur_mod_idx];
          bool dup = false;
          for (uint32_t k = 0; k < mod->dep_count; k++) {
            if (mod->deps[k] == dep_idx) { dup = true; break; }
          }
          if (dup) continue;
          if (mod->dep_count == TMT_MAX_DEP_EDGES) {
            error = "edge limit exceeded (64 dependencies per module)";
            goto limit;
          }
          mod->deps[mod->dep_count++] = dep_idx;
        }
      }
      in_continuation = next_cont;
    }
  }
  /* Visit one child at a time. Each stack entry is a distinct active node. */
  uint32_t stack[TMT_MAX_DEP_NODES], next[TMT_MAX_DEP_NODES] = {0};
  uint8_t state[TMT_MAX_DEP_NODES] = {0};
  uint32_t out_count = 0;
  if (node_count > max_ordered) goto node_limit;
  for (uint32_t start = 0; start < node_count; start++) {
    if (state[start]) continue;
    uint32_t sp = 0;
    stack[sp++] = start;
    while (sp) {
      uint32_t u = stack[sp - 1];
      state[u] = 1;
      if (next[u] < nodes[u].dep_count) {
        uint32_t v = nodes[u].deps[next[u]++];
        if (state[v] == 1) {
          error = "cycle in local module dependencies";
          goto invalid;
        }
        if (!state[v]) stack[sp++] = v;
        continue;
      }
      state[u] = 2;
      sp--;
      if (out_graph) out_graph->order[out_count] = u;
      snprintf(ordered[out_count++], TMT_MAX_PATH, "%s", nodes[u].path);
    }
  }
  if (out_graph && node_count) {
    out_graph->nodes = nodes;
    out_graph->count = node_count;
  } else {
    free(nodes);
  }
  free(out_buf);
  return out_count;

node_limit:
  error = "node limit exceeded (512 modules)";
  goto limit;
path_limit:
  error = "module path length limit exceeded";
limit:
  failure = DEP_LIMIT;
invalid:
  snprintf(err_out, err_cap, "F* dependency graph: %s", error);
  free(out_buf);
  free(nodes);
  return failure;
#endif
}

bool tmt_fstar_build_dep_graph(const tmt_config *cfg,
                               char files[][TMT_MAX_PATH], uint32_t file_count,
                               tmt_dep_graph *out_graph,
                               int *abnormal_kind_out,
                               char *err, size_t err_cap) {
  if (out_graph) { out_graph->nodes = NULL; out_graph->count = 0; }
  if (abnormal_kind_out) *abnormal_kind_out = 0;
#ifdef _WIN32
  (void)cfg; (void)files; (void)file_count;
  snprintf(err, err_cap, "--check-dependents is not yet supported on Windows");
  return false;
#else
  const char (*inc_dirs)[TMT_MAX_PATH] = cfg->proof_dirs;
  uint32_t inc_count = cfg->proof_dir_count;

  /* Also scan include directories for sibling .fst modules so single-file targets discover callers */
  char (*all_fst)[TMT_MAX_PATH] = (char (*)[TMT_MAX_PATH])calloc(TMT_MAX_FILES, TMT_MAX_PATH);
  if (!all_fst) {
    snprintf(err, err_cap, "out of memory collecting modules for --check-dependents");
    return false;
  }
  uint32_t all_count = 0;
  bool overflow = file_count > TMT_MAX_FILES;
  for (uint32_t i = 0; i < file_count && !overflow; i++) {
    char rp[PATH_MAX];
    const char *norm = resolve_abs_path(files[i], rp, sizeof(rp));
    if (strlen(norm) >= TMT_MAX_PATH) {
      free(all_fst);
      snprintf(err, err_cap, "target module path length limit exceeded");
      return false;
    }
    bool dup = false;
    for (uint32_t k = 0; k < all_count; k++) {
      if (strcmp(all_fst[k], norm) == 0) { dup = true; break; }
    }
    if (!dup) snprintf(all_fst[all_count++], TMT_MAX_PATH, "%s", norm);
  }
  /* Use the same search space as checkpointing. The flat overlay cannot
     represent a nested module unless its parent is itself an include root. */
  for (size_t i = 0; i < cfg->proof_input_count && !overflow; i++) {
    const char *full = cfg->proof_inputs[i];
    if (!ends_with_str(full, ".fst") && !ends_with_str(full, ".fsti")) continue;
    char parent[TMT_MAX_PATH];
    dir_name_copy(full, parent, sizeof(parent));
    bool direct = !strcmp(parent, cfg->work_root);
    for (uint32_t j = 0; j < inc_count; j++) {
      if (!strcmp(parent, inc_dirs[j])) { direct = true; break; }
    }
    if (!direct) {
      free(all_fst);
      snprintf(err, err_cap, "nested module '%s' requires its own -I directory for --check-dependents", full);
      return false;
    }
    if (!ends_with_str(full, ".fst")) continue;
    char rp[PATH_MAX];
    const char *norm = resolve_abs_path(full, rp, sizeof(rp));
    if (strlen(norm) >= TMT_MAX_PATH) {
      free(all_fst);
      snprintf(err, err_cap, "sibling module path length limit exceeded");
      return false;
    }
    uint32_t k = 0;
    while (k < all_count && strcmp(all_fst[k], norm)) k++;
    if (k != all_count) continue;
    if (all_count == TMT_MAX_FILES) overflow = true;
    else strcpy(all_fst[all_count++], norm);
  }

  if (overflow) {
    free(all_fst);
    snprintf(err, err_cap, "sibling module limit exceeded (%d files) for --check-dependents", TMT_MAX_FILES);
    return false;
  }
  char (*ordered)[TMT_MAX_PATH] = (char (*)[TMT_MAX_PATH])calloc(TMT_MAX_FILES, TMT_MAX_PATH);
  if (!ordered) {
    free(all_fst);
    snprintf(err, err_cap, "out of memory ordering dependency graph");
    return false;
  }
  char dep_err[512] = "";
  uint32_t n = collect_topo_deps(cfg, all_fst, all_count, inc_dirs, inc_count,
                                 ordered, TMT_MAX_FILES, out_graph,
                                 abnormal_kind_out, dep_err, sizeof(dep_err));
  free(ordered);
  if (n && n <= TMT_MAX_FILES && out_graph) {
    for (uint32_t i = 0; i < all_count; i++) {
      uint32_t j = 0;
      while (j < out_graph->count && (!out_graph->nodes[j].has_rule ||
             strcmp(out_graph->nodes[j].path, all_fst[i]))) j++;
      if (j == out_graph->count) {
        snprintf(dep_err, sizeof(dep_err), "missing dependency rule for '%s'", all_fst[i]);
        n = 0;
        break;
      }
    }
  }
  free(all_fst);
  if (n == DEP_LIMIT || n == UINT32_MAX || n == 0 || !out_graph || out_graph->count == 0) {
    if (dep_err[0]) {
      snprintf(err, err_cap, "failed to build F* module dependency graph for --check-dependents: %s", dep_err);
    } else {
      snprintf(err, err_cap, "failed to build F* module dependency graph for --check-dependents (fstar.exe --dep full failed)");
    }
    if (err_cap > 0) tmt_utf8_truncate_inplace(err, err_cap - 1);
    return false;
  }
  return true;
#endif
}

static uint32_t collect_reverse_dependents(const tmt_dep_graph *g, const char *mut_file,
                                           uint32_t *out_indices, uint32_t max_out,
                                           bool *overflow_out) {
  if (overflow_out) *overflow_out = false;
  if (!g || !g->nodes || g->count == 0) return UINT32_MAX;
  char rp[PATH_MAX];
  const char *norm_mut = resolve_abs_path(mut_file, rp, sizeof(rp));
  uint32_t root = UINT32_MAX;
  for (uint32_t i = 0; i < g->count; i++) {
    if (strcmp(g->nodes[i].path, norm_mut) == 0) { root = i; break; }
  }
  if (root == UINT32_MAX) return UINT32_MAX;

  bool affected[TMT_MAX_DEP_NODES] = {false};
  affected[root] = true;
  uint32_t count = 0;
  for (uint32_t i = 0; i < g->count; i++) {
    uint32_t u = g->order[i];
    if (u == root) continue;
    for (uint32_t j = 0; j < g->nodes[u].dep_count; j++) {
      if (!affected[g->nodes[u].deps[j]]) continue;
      affected[u] = true;
      if (count == max_out) {
        if (overflow_out) *overflow_out = true;
        return count;
      }
      out_indices[count++] = u;
      break;
    }
  }
  return count;
}

static bool copy_checked_except(const char *src_cache, const char *dst_cache, const char *skip_checked,
                                bool read_only) {
  if (!tmt_mkdir_p(dst_cache)) return false;
  char abs_src[PATH_MAX];
  const char *norm_src = resolve_abs_path(src_cache, abs_src, sizeof(abs_src));
#ifdef _WIN32
  (void)read_only;
  char pat[TMT_MAX_PATH];
  snprintf(pat, sizeof(pat), "%s\\*", norm_src);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    if (fd.cFileName[0] == '.' || !ends_with_str(fd.cFileName, ".checked")) continue;
    if (skip_checked && strcmp(fd.cFileName, skip_checked) == 0) continue;
    char src[TMT_MAX_PATH], dst[TMT_MAX_PATH];
    snprintf(src, sizeof(src), "%s\\%s", norm_src, fd.cFileName);
    snprintf(dst, sizeof(dst), "%s\\%s", dst_cache, fd.cFileName);
    if (!tmt_copy_file(src, dst)) { FindClose(h); return false; }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  return true;
#else
  DIR *d = opendir(norm_src);
  if (!d) return false;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.' || !ends_with_str(ent->d_name, ".checked")) continue;
    if (skip_checked && strcmp(ent->d_name, skip_checked) == 0) continue;
    char src[TMT_MAX_PATH], dst[TMT_MAX_PATH];
    snprintf(src, sizeof(src), "%s/%s", norm_src, ent->d_name);
    snprintf(dst, sizeof(dst), "%s/%s", dst_cache, ent->d_name);
    if (read_only && symlink(src, dst) == 0) continue;
#ifdef __APPLE__
    if (clonefile(src, dst, 0) == 0) continue;
#endif
    if (!tmt_copy_file(src, dst)) { closedir(d); return false; }
  }
  closedir(d);
  return true;
#endif
}

/* Both sides of the downstream comparison use the same flat source tree.
   Copies also prevent writes through a link into a user-owned source file. */
static bool stage_modules(const tmt_dep_graph *graph, const char *overlay, const char *mutated) {
  if (!tmt_mkdir_p(overlay)) return false;
  for (uint32_t i = 0; i < graph->count; i++) {
    const char *src = graph->nodes[i].path;
    const char *name = base_name(src);
    for (uint32_t j = 0; j < i; j++) {
      if (!strcmp(name, base_name(graph->nodes[j].path))) return false;
    }
    char dst[TMT_MAX_PATH], intf[TMT_MAX_PATH];
    int n = snprintf(dst, sizeof(dst), "%s/%s", overlay, name);
    if (n < 0 || (size_t)n + 1 >= sizeof(dst)) return false;
    if ((!mutated || strcmp(name, mutated)) && !tmt_copy_file(src, dst)) return false;
    if (!ends_with_str(src, ".fst")) continue;
    n = snprintf(intf, sizeof(intf), "%si", src);
    if (n < 0 || (size_t)n >= sizeof(intf)) return false;
    bool in_graph = false;
    for (uint32_t j = 0; j < graph->count; j++) {
      if (!strcmp(intf, graph->nodes[j].path)) { in_graph = true; break; }
    }
    if (!in_graph && tmt_file_exists(intf)) {
      strcat(dst, "i");
      if (!tmt_copy_file(intf, dst)) return false;
    }
  }
  return true;
}

bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const uint32_t *input_index, const char *cache_dir,
                                    double *max_file_sec,
                                    const tmt_dep_graph *reverse_graph, const char *seed_cache,
                                    tmt_baseline_timing *timings_out, size_t max_timings,
                                    size_t *timing_count_out,
                                    int *abnormal_kind_out,
                                    char *err, size_t err_cap) {
  if (!reverse_graph && max_file_sec) *max_file_sec = 0.0;
  if (!reverse_graph && timing_count_out) *timing_count_out = 0;
  if (abnormal_kind_out) *abnormal_kind_out = 0;
  if (!tmt_mkdir_p(cache_dir)) {
    snprintf(err, err_cap, "failed to create baseline cache dir '%s'", cache_dir);
    return false;
  }

  /* Keep the module lists off the stack for native Windows builds. */
  const char (*inc_dirs)[TMT_MAX_PATH] = cfg->proof_dirs;
  uint32_t inc_count = cfg->proof_dir_count;
  char (*build_order)[TMT_MAX_PATH] = calloc(TMT_MAX_FILES, sizeof(*build_order));
  bool ok = false;
  if (!build_order) {
    snprintf(err, err_cap, "out of memory preparing the baseline module list");
    return false;
  }
  char overlay[TMT_MAX_PATH] = "";
  uint32_t build_count = 0;
  if (reverse_graph) {
    /* Validate exactly the downstream modules Stage 3 will use, once each. */
    bool needed[TMT_MAX_DEP_NODES] = {false};
    for (uint32_t i = 0; i < file_count; i++) {
      uint32_t indices[256];
      bool overflow = false;
      uint32_t n = collect_reverse_dependents(reverse_graph, files[i], indices, 256, &overflow);
      if (n == UINT32_MAX) {
        snprintf(err, err_cap, "F* dependency graph missing target '%s' for --check-dependents", files[i]);
        goto done;
      }
      if (overflow) {
        snprintf(err, err_cap, "reverse dependent count exceeded limit (256) for --check-dependents");
        goto done;
      }
      for (uint32_t j = 0; j < n; j++) needed[indices[j]] = true;
    }
    for (uint32_t i = 0; i < reverse_graph->count; i++) {
      uint32_t u = reverse_graph->order[i];
      if (needed[u]) snprintf(build_order[build_count++], TMT_MAX_PATH, "%s", reverse_graph->nodes[u].path);
    }
  } else {
    int dep_abnormal = 0;
    char dep_err[512] = "";
    build_count = collect_topo_deps(cfg, files, file_count, inc_dirs, inc_count,
                                    build_order, TMT_MAX_FILES, NULL,
                                    &dep_abnormal, dep_err, sizeof(dep_err));
    if (build_count > 0 && build_count <= TMT_MAX_FILES) {
      for (uint32_t i = 0; i < file_count; i++) {
        char rp[PATH_MAX];
        const char *target = resolve_abs_path(files[i], rp, sizeof(rp));
        uint32_t j = 0;
        while (j < build_count && strcmp(build_order[j], target)) j++;
        if (j == build_count) {
          snprintf(dep_err, sizeof(dep_err), "F* dependency graph missing target '%s'", files[i]);
          build_count = DEP_LIMIT;
          break;
        }
      }
    }
    if (build_count == DEP_LIMIT && !cfg->check_dependents) {
      fprintf(stderr, "warning: %s; falling back to verification in input order\n", dep_err);
      uint32_t original[TMT_MAX_FILES] = {0};
      for (uint32_t i = 0; i < file_count; i++) {
        uint32_t pos = input_index ? input_index[i] : i;
        if (pos >= TMT_MAX_FILES || original[pos]) {
          snprintf(err, err_cap, "invalid input order for F* baseline");
          goto done;
        }
        original[pos] = i + 1;
      }
      build_count = 0;
      for (uint32_t i = 0; i < TMT_MAX_FILES; i++) {
        if (original[i]) snprintf(build_order[build_count++], TMT_MAX_PATH, "%s", files[original[i] - 1]);
      }
    }
    if (dep_abnormal != 0 || build_count == UINT32_MAX || build_count == DEP_LIMIT) {
      if (abnormal_kind_out) *abnormal_kind_out = dep_abnormal;
      snprintf(err, err_cap, "%s", dep_err[0] ? dep_err : "F* dependency discovery failed abnormally");
      goto done;
    }
    if (build_count == 0) {
      for (uint32_t i = 0; i < file_count; i++) {
        snprintf(build_order[build_count++], TMT_MAX_PATH, "%s", files[i]);
      }
    }
  }

  char *const *extra_argv = cfg->extra_argv;
  int extra_argc = cfg->extra_argc;
  if (reverse_graph && build_count) {
    int n = snprintf(overlay, sizeof(overlay), "%s/src", cache_dir);
    if (n < 0 || (size_t)n >= sizeof(overlay) ||
        !copy_checked_except(seed_cache, cache_dir, NULL, false) ||
        !stage_modules(reverse_graph, overlay, NULL)) {
      snprintf(err, err_cap, "cannot prepare downstream baseline overlay or cache");
      goto done;
    }
    for (uint32_t i = 0; i < build_count; i++) {
      char stale[TMT_MAX_PATH];
      n = snprintf(stale, sizeof(stale), "%s/%s.checked", cache_dir, base_name(build_order[i]));
      if (n < 0 || (size_t)n >= sizeof(stale) || (remove(stale) && errno != ENOENT)) {
        snprintf(err, err_cap, "cannot invalidate downstream baseline cache");
        goto done;
      }
    }
  }

  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);
  bool explicit_rlimit = false;
  for (int j = 0; j < extra_argc; j++) {
    if (strcmp(extra_argv[j], "--z3rlimit") == 0) explicit_rlimit = true;
  }

  for (uint32_t i = 0; i < build_count; i++) {
    char *argv[13 + 2 * TMT_MAX_PROOF_DIRS + 32];
    int argc = 0;
    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--query_stats";
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
    argv[argc++] = "--cache_checked_modules";
    argv[argc++] = "--cache_dir";
    argv[argc++] = (char *)cache_dir;
    if (!explicit_rlimit) {
      argv[argc++] = "--z3rlimit";
      argv[argc++] = rlimit_buf;
    }
    if (reverse_graph) {
      argv[argc++] = "--include";
      argv[argc++] = overlay;
    }
    for (uint32_t j = 0; j < inc_count; j++) {
      argv[argc++] = "--include";
      argv[argc++] = (char *)inc_dirs[j];
    }
    for (int j = 0; j < extra_argc; j++) {
      argv[argc++] = extra_argv[j];
    }
    char staged[TMT_MAX_PATH];
    if (reverse_graph) {
      int n = snprintf(staged, sizeof(staged), "%s/%s", overlay, base_name(build_order[i]));
      if (n < 0 || (size_t)n >= sizeof(staged)) {
        snprintf(err, err_cap, "downstream module path too long");
        goto done;
      }
    }
    argv[argc++] = reverse_graph ? staged : build_order[i];
    argv[argc] = NULL;

    char display_path[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg->work_root, build_order[i], display_path, sizeof(display_path));
    if (cfg->verbose && !cfg->quiet) {
      fprintf(stderr, "Baseline F* [%u/%u] %s\n", i + 1, build_count, display_path);
      fflush(stderr);
    }
    double t0 = tmt_now_ms();
    bool timed_out = false;
    char fstar_err[512];
    uint32_t base_to = cfg->baseline_timeout_sec > 0 ? cfg->baseline_timeout_sec : (cfg->timeout_sec * 6);
    int rc = tmt_run_cmd_timeout(argv, reverse_graph ? overlay : NULL, base_to, cfg->kill_grace_sec,
                                 &timed_out, fstar_err, sizeof(fstar_err));
    double elapsed_ms = tmt_now_ms() - t0;
    double elapsed_sec = elapsed_ms / 1000.0;
    if (cfg->verbose && !cfg->quiet) {
      fprintf(stderr, "Baseline F* [%u/%u] %s: %.1fs (%s)\n", i + 1, build_count,
              display_path, elapsed_sec, timed_out ? "timed out" : (rc == 0 ? "ok" : "failed"));
    }
    if (max_file_sec && elapsed_sec > *max_file_sec) *max_file_sec = elapsed_sec;

    if (timings_out && timing_count_out && *timing_count_out < max_timings) {
      tmt_baseline_timing *bt = &timings_out[(*timing_count_out)++];
      memset(bt, 0, sizeof(*bt));
      snprintf(bt->file, sizeof(bt->file), "%s", display_path);
      bt->duration_ms = elapsed_ms;
      snprintf(bt->status, sizeof(bt->status), "%s",
               timed_out ? "timeout" : (rc == 0 ? "ok" : "failed"));
    }

    if (timed_out) {
      if (abnormal_kind_out) *abnormal_kind_out = 1;
      snprintf(err, err_cap, "baseline verification timed out after %us on %s (increase with --baseline-timeout SEC)",
               base_to, build_order[i]);
      if (err_cap > 0) tmt_utf8_truncate_inplace(err, err_cap - 1);
      goto done;
    }
    if (rc != 0) {
      if (abnormal_kind_out && (rc == TMT_SOLVER_FAILURE || tmt_rc_is_signal_or_crash(rc))) *abnormal_kind_out = 2;
      char *nl = strchr(fstar_err, '\n');
      if (nl) *nl = '\0';
      size_t el = strlen(fstar_err);
      while (el > 0 && (fstar_err[el - 1] == '\r' || fstar_err[el - 1] == ' ')) fstar_err[--el] = '\0';
      tmt_utf8_truncate_inplace(fstar_err, 200);
      if (fstar_err[0]) {
        snprintf(err, err_cap, "baseline verification failed on %s (exit %d): %s",
                 build_order[i], rc, fstar_err);
      } else {
        snprintf(err, err_cap, "baseline verification failed on %s (exit %d)",
                 build_order[i], rc);
      }
      if (err_cap > 0) tmt_utf8_truncate_inplace(err, err_cap - 1);
      goto done;
    }
  }
  ok = true;
done:
  free(build_order);
  return ok;
}

static int invoke_fstar_trial(const tmt_config *cfg,
                              const char *mut_path,
                              const char *wcache_dir,
                              const char *overlay,
                              const char *admit_target,
                              bool downstream, bool write_checked,
                              bool *timed_out,
                              bool *grace_escalated,
                              char *err_buf, size_t err_cap) {
  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);

  char *argv[16 + 2 * TMT_MAX_PROOF_DIRS + 32];
  int argc = 0;
  argv[argc++] = (char *)cfg->fstar_exe;
  argv[argc++] = "--query_stats";
  if (!admit_target || !admit_target[0]) {
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
  }
  if (write_checked) {
    argv[argc++] = "--cache_checked_modules";
  }
  argv[argc++] = "--z3rlimit";
  argv[argc++] = rlimit_buf;
  argv[argc++] = "--cache_dir";
  argv[argc++] = (char *)wcache_dir;
  if (admit_target && admit_target[0]) {
    argv[argc++] = "--admit_except";
    argv[argc++] = (char *)admit_target;
  }
  argv[argc++] = "--include";
  argv[argc++] = (char *)overlay;
  for (uint32_t j = 0; j < cfg->proof_dir_count; j++) {
    argv[argc++] = "--include";
    argv[argc++] = (char *)cfg->proof_dirs[j];
  }
  for (int j = 0; j < cfg->extra_argc; j++) argv[argc++] = cfg->extra_argv[j];
  argv[argc++] = (char *)mut_path;
  argv[argc] = NULL;

  /* Target baseline and stages 1/2 inherit the invocation cwd. Only the
     downstream baseline and stage 3 resolve imports from the staged tree. */
  return tmt_run_cmd_timeout_ex(argv, downstream ? overlay : NULL, cfg->timeout_sec, cfg->kill_grace_sec,
                                timed_out, grace_escalated, err_buf, err_cap);
}

uint32_t tmt_fstar_count_reverse_dependents(const tmt_dep_graph *g, const char *mut_file) {
  uint32_t tmp[256];
  return collect_reverse_dependents(g, mut_file, tmp, 256, NULL);
}

static bool format_fstar_infra_rc(int rc, const char *dep_base, char *detail, size_t detail_cap) {
  if (rc == TMT_SOLVER_FAILURE) {
    snprintf(detail, detail_cap, "Z3 solver failed to start, was killed or ran out of memory%s%s",
             dep_base ? " on dependent " : "", dep_base ? dep_base : "");
    return true;
  }
#ifdef _WIN32
  if (rc == -1) {
    if (dep_base) snprintf(detail, detail_cap, "F* process failed to launch on dependent %s", dep_base);
    else snprintf(detail, detail_cap, "F* process failed to launch");
    return true;
  }
  if (rc < 0) {
    unsigned int ucode = (unsigned int)rc;
    if (dep_base) snprintf(detail, detail_cap, "F* process crashed on dependent %s (status 0x%08x)", dep_base, ucode);
    else snprintf(detail, detail_cap, "F* process crashed (status 0x%08x)", ucode);
    return true;
  }
  if (rc >= 126) {
    if (dep_base) snprintf(detail, detail_cap, "F* process failed to launch on dependent %s (exit %d)", dep_base, rc);
    else snprintf(detail, detail_cap, "F* process failed to launch (exit %d)", rc);
    return true;
  }
  return false;
#else
  if (rc <= -1000) {
    int sig = -(rc + 1000);
    if (dep_base) snprintf(detail, detail_cap, "F* process killed by signal %d on dependent %s", sig, dep_base);
    else snprintf(detail, detail_cap, "F* process killed by signal %d", sig);
    return true;
  }
  if (rc < 0 || rc >= 126) {
    if (dep_base) snprintf(detail, detail_cap, "F* process failed to launch on dependent %s (exit %d)", dep_base, rc);
    else snprintf(detail, detail_cap, "F* process failed to launch (exit %d)", rc);
    return true;
  }
  return false;
#endif
}

bool tmt_fstar_check_mutant(const tmt_config *cfg,
                            const tmt_mutant *m,
                            const char *src_bytes, size_t src_len,
                            const char *baseline_cache_dir,
                            const char *worker_dir,
                            const tmt_dep_graph *dep_graph,
                            bool *proof_passed, bool *timed_out,
                            bool *grace_exited, bool *grace_escalated,
                            bool *abnormal_signal,
                            char *detail, size_t detail_cap) {
  *proof_passed = false;
  *timed_out = false;
  if (grace_exited) *grace_exited = false;
  if (grace_escalated) *grace_escalated = false;
  if (abnormal_signal) *abnormal_signal = false;
  if (detail && detail_cap > 0) detail[0] = '\0';

  char overlay_dir[TMT_MAX_PATH], wcache_dir[TMT_MAX_PATH], marker_path[TMT_MAX_PATH];
  snprintf(overlay_dir, sizeof(overlay_dir), "%s/src", worker_dir);
  snprintf(wcache_dir, sizeof(wcache_dir), "%s/cache", worker_dir);
  snprintf(marker_path, sizeof(marker_path), "%s/.cache_for", worker_dir);

  const char *fname = base_name(m->canonical_file[0] ? m->canonical_file : m->file);

  uint32_t dep_indices[256];
  uint32_t dep_count = 0;
  bool dep_overflow = false;
  if (cfg->check_dependents) {
    dep_count = collect_reverse_dependents(dep_graph, m->file, dep_indices, 256, &dep_overflow);
    if (dep_count == UINT32_MAX) {
      snprintf(detail, detail_cap, "F* dependency graph missing target '%s' for --check-dependents", m->file);
      return false;
    }
    if (dep_overflow) {
      snprintf(detail, detail_cap, "reverse dependent count exceeded limit (256) for --check-dependents");
      return false;
    }
  }

  /* Reuse worker cache across mutants of the same file (zero rm -rf / opendir overhead!) */
  bool cache_reused = false;
  size_t mlen = 0;
  char *prev_fname = tmt_read_file(marker_path, &mlen);
  if (prev_fname) {
    if (strcmp(prev_fname, fname) == 0 && tmt_dir_exists(overlay_dir) && tmt_dir_exists(wcache_dir)) {
      cache_reused = true;
    }
    free(prev_fname);
  }
  if (!cache_reused) {
    tmt_rm_rf(worker_dir);
    if (!tmt_mkdir_p(overlay_dir) || !tmt_mkdir_p(wcache_dir)) return false;
    char skip_checked[TMT_MAX_PATH];
    snprintf(skip_checked, sizeof(skip_checked), "%s.checked", fname);
    bool read_only = dep_count == 0 && !strstr(cfg->fstar_args, "--cache_checked_modules");
    if (!copy_checked_except(baseline_cache_dir, wcache_dir, skip_checked, read_only)) {
      snprintf(detail, detail_cap, "failed to prepare worker cache from '%s'", baseline_cache_dir);
      return false;
    }
  }

  size_t rlen = strlen(m->replacement_text);
  size_t first = m->cand.edit.first;
  size_t last = m->cand.edit.last;
  if (first >= last || last > src_len) return false;
  size_t new_len = first + rlen + (src_len - last);
  char *mutated = (char *)malloc(new_len + 1);
  if (!mutated) return false;
  memcpy(mutated, src_bytes, first);
  memcpy(mutated + first, m->replacement_text, rlen);
  memcpy(mutated + first + rlen, src_bytes + last, src_len - last);
  mutated[new_len] = '\0';

  char mut_path[TMT_MAX_PATH];
  snprintf(mut_path, sizeof(mut_path), "%s/%s", overlay_dir, fname);
  bool wrote = tmt_write_file(mut_path, mutated, new_len);
  free(mutated);
  if (!wrote) return false;

  char err_buf[512];
  int rc = 0;

  if (cfg->check_dependents && !cache_reused && !stage_modules(dep_graph, overlay_dir, fname)) {
    snprintf(detail, detail_cap, "cannot prepare F* source overlay");
    return false;
  }

  if (!cache_reused) tmt_write_file(marker_path, fname, strlen(fname));

  /* Sound 2-stage proof oracle:
     Stage 1 checks only the enclosing binding via `--admit_except Module.fn`.
     If Stage 1 rejects -> mathematically guaranteed PROOF_KILLED (no Stage 2 needed!).
     If Stage 1 accepts and not `--fast-fn` -> Stage 2 confirms against full module! */
  if (!cfg->no_fast_stage && m->module_name[0] && m->enclosing_fn[0]) {
    char admit_target[256];
    snprintf(admit_target, sizeof(admit_target), "%s.%s", m->module_name, m->enclosing_fn);
    rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, overlay_dir, admit_target, false, false,
                            timed_out, grace_escalated, err_buf, sizeof(err_buf));
    if (*timed_out) {
#ifndef _WIN32
      if (grace_exited) *grace_exited = !(grace_escalated && *grace_escalated);
#endif
      snprintf(detail, detail_cap, "F* verification timed out after %us (stage 1: --admit_except%s)", cfg->timeout_sec,
               (grace_escalated && *grace_escalated) ? ", SIGKILL after --kill-grace" : "");
      return true;
    }
    if (format_fstar_infra_rc(rc, NULL, detail, detail_cap)) {
      if (abnormal_signal && (rc == TMT_SOLVER_FAILURE || tmt_rc_is_signal_or_crash(rc))) *abnormal_signal = true;
      return false;
    }
    if (rc != 0) {
      *proof_passed = false;
      char *nl = strchr(err_buf, '\n');
      if (nl) *nl = '\0';
      tmt_utf8_truncate_inplace(err_buf, 200);
      snprintf(detail, detail_cap, "%s", err_buf[0] ? err_buf : "F* verification rejected mutant");
      return true;
    }
    if (cfg->fast_fn && dep_count == 0) {
      *proof_passed = true;
      snprintf(detail, detail_cap, "F* proof accepted mutant (--fast-fn)");
      return true;
    }
  }

  /* A failed Stage 2 can also leave a partially updated cache. */
  if (dep_count > 0) remove(marker_path);
  /* Stage 2 (or single-stage when --no-fast-stage): full-module verification */
  rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, overlay_dir, NULL, false, dep_count > 0,
                          timed_out, grace_escalated, err_buf, sizeof(err_buf));
  if (*timed_out) {
#ifndef _WIN32
    if (grace_exited) *grace_exited = !(grace_escalated && *grace_escalated);
#endif
    snprintf(detail, detail_cap, "F* verification timed out after %us (stage 2: full module%s)", cfg->timeout_sec,
             (grace_escalated && *grace_escalated) ? ", SIGKILL after --kill-grace" : "");
    return true;
  }
  if (format_fstar_infra_rc(rc, NULL, detail, detail_cap)) {
    if (abnormal_signal && (rc == TMT_SOLVER_FAILURE || tmt_rc_is_signal_or_crash(rc))) *abnormal_signal = true;
    return false;
  }
  if (rc != 0) {
    *proof_passed = false;
    char *nl = strchr(err_buf, '\n');
    if (nl) *nl = '\0';
    tmt_utf8_truncate_inplace(err_buf, 200);
    snprintf(detail, detail_cap, "%s", err_buf[0] ? err_buf : "F* verification rejected mutant");
    return true;
  }

  /* Optional Stage 3 (--check-dependents): re-verify reverse-dependent local modules */
  if (dep_count > 0) {
    for (uint32_t di = 0; di < dep_count; di++) {
      const char *dep_path = dep_graph->nodes[dep_indices[di]].path;
      const char *dep_base = base_name(dep_path);
      char stale_chk[TMT_MAX_PATH];
      snprintf(stale_chk, sizeof(stale_chk), "%s/%s.checked", wcache_dir, dep_base);
      if (remove(stale_chk) && errno != ENOENT) return false;
    }
    for (uint32_t di = 0; di < dep_count; di++) {
      const char *dep_path = dep_graph->nodes[dep_indices[di]].path;
      const char *dep_base = base_name(dep_path);
      char staged_dep[TMT_MAX_PATH];
      snprintf(staged_dep, sizeof(staged_dep), "%s/%s", overlay_dir, dep_base);
      rc = invoke_fstar_trial(cfg, staged_dep, wcache_dir, overlay_dir, NULL, true, (di + 1 < dep_count),
                              timed_out, grace_escalated, err_buf, sizeof(err_buf));
      if (*timed_out) {
#ifndef _WIN32
        if (grace_exited) *grace_exited = !(grace_escalated && *grace_escalated);
#endif
        snprintf(detail, detail_cap, "dependent module %s timed out after %us (stage 3: --check-dependents%s)", dep_base, cfg->timeout_sec,
                 (grace_escalated && *grace_escalated) ? ", SIGKILL after --kill-grace" : "");
        return true;
      }
      if (format_fstar_infra_rc(rc, dep_base, detail, detail_cap)) {
        if (abnormal_signal && (rc == TMT_SOLVER_FAILURE || tmt_rc_is_signal_or_crash(rc))) *abnormal_signal = true;
        return false;
      }
      if (rc != 0) {
        *proof_passed = false;
        char *nl = strchr(err_buf, '\n');
        if (nl) *nl = '\0';
        tmt_utf8_truncate_inplace(err_buf, 160);
        snprintf(detail, detail_cap, "killed by dependent %s: %s",
                 dep_base, err_buf[0] ? err_buf : "verification failed");
        return true;
      }
    }
  }

  *proof_passed = true;
  snprintf(detail, detail_cap, dep_count > 0
           ? "F* proof accepted mutant across module and %u dependent(s)"
           : "F* proof accepted mutant",
           dep_count);
  return true;
}
