#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int split_extra_args(const char *s, char *storage, size_t storage_cap,
                            char **out, int max_out) {
  if (!s || !s[0]) return 0;
  size_t len = strlen(s);
  if (len >= storage_cap) len = storage_cap - 1;
  memcpy(storage, s, len);
  storage[len] = '\0';

  int count = 0;
  char *p = storage;
  while (*p && count < max_out) {
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) break;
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

static void add_unique_include(char dirs[][TMT_MAX_PATH], uint32_t *count, uint32_t max_dirs, const char *dir) {
  if (!dir || !dir[0] || *count >= max_dirs) return;
  char rp[PATH_MAX];
  const char *norm = resolve_abs_path(dir, rp, sizeof(rp));
  for (uint32_t i = 0; i < *count; i++) {
    if (strcmp(dirs[i], norm) == 0) return;
  }
  snprintf(dirs[*count], TMT_MAX_PATH, "%s", norm);
  (*count)++;
}

#ifndef _WIN32
static bool is_under_any_dir(const char *path, char dirs[][TMT_MAX_PATH], uint32_t dir_count) {
  char rp[PATH_MAX];
  const char *norm = resolve_abs_path(path, rp, sizeof(rp));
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
static bool append_dep_out(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
  if (!*buf) return false;
  if (*len + n + 1 > *cap) {
    size_t ncap = *cap;
    while (ncap < *len + n + 1) {
      if (ncap >= 16777216) return false;
      ncap *= 2;
      if (ncap > 16777216) ncap = 16777216;
    }
    if (*len + n + 1 > ncap) return false;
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

/* Discover local project .fst dependencies in topological order using `fstar.exe --dep full`. */
static uint32_t collect_topo_deps(const tmt_config *cfg,
                                  char target_files[][TMT_MAX_PATH], uint32_t target_count,
                                  char inc_dirs[][TMT_MAX_PATH], uint32_t inc_count,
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
    char *argv[256];
    int argc = 0;
    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--dep";
    argv[argc++] = "full";
    for (uint32_t i = 0; i < inc_count && argc < 100; i++) {
      argv[argc++] = "--include";
      argv[argc++] = inc_dirs[i];
    }
    for (uint32_t i = 0; i < target_count && argc < 240; i++) {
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
        snprintf(err_out, err_cap, "fstar.exe --dep full output exceeded 16 MiB limit or ran out of memory");
      }
      return 0;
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
      snprintf(err_out, err_cap, "fstar.exe --dep full output exceeded 16 MiB limit or ran out of memory");
    }
    free(out_buf);
    return 0;
  }
  if (!timed_out && g_tmt_interrupted == 0 && !stdout_eof && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    terminate_dep_pgroup(pid, 0, &status, &exited);
    if (err_out && err_cap > 0) {
      snprintf(err_out, err_cap, "fstar.exe --dep full stdout was incomplete before EOF");
    }
    free(out_buf);
    return 0;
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

  typedef struct {
    char path[TMT_MAX_PATH];
    uint32_t deps[64];
    uint32_t dep_count;
    int state;
  } dep_node;

  const uint32_t max_nodes = 512;
  dep_node *nodes = (dep_node *)calloc(max_nodes, sizeof(dep_node));
  uint32_t node_count = 0;

  if (out_buf && out_buf_len > 0 && nodes) {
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
        if (ends_with_str(lhs, ".fst.checked")) {
          char mod_fst[TMT_MAX_PATH];
          size_t mlen = strlen(lhs) - 8;
          if (mlen < sizeof(mod_fst)) {
            memcpy(mod_fst, lhs, mlen);
            mod_fst[mlen] = '\0';
            if (tmt_file_exists(mod_fst) && is_under_any_dir(mod_fst, inc_dirs, inc_count)) {
              char rp[PATH_MAX];
              const char *norm_mod = resolve_abs_path(mod_fst, rp, sizeof(rp));
              uint32_t mod_idx = UINT32_MAX;
              for (uint32_t i = 0; i < node_count; i++) {
                if (strcmp(nodes[i].path, norm_mod) == 0) { mod_idx = i; break; }
              }
              if (mod_idx == UINT32_MAX && node_count < max_nodes) {
                mod_idx = node_count++;
                snprintf(nodes[mod_idx].path, TMT_MAX_PATH, "%s", norm_mod);
              }
              cur_mod_idx = mod_idx;
            }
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
          if (!ends_with_str(tok, ".fst.checked")) continue;
          size_t tlen = strlen(tok) - 8;
          if (tlen >= TMT_MAX_PATH) continue;
          char dep_fst[TMT_MAX_PATH];
          memcpy(dep_fst, tok, tlen);
          dep_fst[tlen] = '\0';
          if (!tmt_file_exists(dep_fst) || !is_under_any_dir(dep_fst, inc_dirs, inc_count)) continue;
          char drp[PATH_MAX];
          const char *norm_dep = resolve_abs_path(dep_fst, drp, sizeof(drp));
          if (strcmp(norm_dep, nodes[cur_mod_idx].path) == 0) continue;

          uint32_t dep_idx = UINT32_MAX;
          for (uint32_t i = 0; i < node_count; i++) {
            if (strcmp(nodes[i].path, norm_dep) == 0) { dep_idx = i; break; }
          }
          if (dep_idx == UINT32_MAX && node_count < max_nodes) {
            dep_idx = node_count++;
            snprintf(nodes[dep_idx].path, TMT_MAX_PATH, "%s", norm_dep);
          }
          if (dep_idx != UINT32_MAX && nodes[cur_mod_idx].dep_count < 64) {
            bool dup = false;
            for (uint32_t k = 0; k < nodes[cur_mod_idx].dep_count; k++) {
              if (nodes[cur_mod_idx].deps[k] == dep_idx) { dup = true; break; }
            }
            if (!dup) nodes[cur_mod_idx].deps[nodes[cur_mod_idx].dep_count++] = dep_idx;
          }
        }
      }
      in_continuation = next_cont;
    }
  }
  free(out_buf);

  uint32_t out_count = 0;
  if (nodes && node_count > 0) {
    uint32_t stack[512];
    uint32_t sp = 0;
    for (uint32_t start = 0; start < node_count; start++) {
      if (nodes[start].state != 0) continue;
      stack[sp++] = start;
      while (sp > 0) {
        uint32_t u = stack[sp - 1];
        if (nodes[u].state == 2) { sp--; continue; }
        if (nodes[u].state == 1) {
          nodes[u].state = 2;
          sp--;
          if (out_count < max_ordered) {
            snprintf(ordered[out_count++], TMT_MAX_PATH, "%s", nodes[u].path);
          }
          continue;
        }
        nodes[u].state = 1;
        for (uint32_t j = 0; j < nodes[u].dep_count; j++) {
          uint32_t v = nodes[u].deps[j];
          if (nodes[v].state == 0 && sp < 512) stack[sp++] = v;
        }
      }
    }
  }
  if (out_graph && nodes && node_count > 0) {
    out_graph->nodes = (tmt_dep_node *)calloc(node_count, sizeof(tmt_dep_node));
    if (out_graph->nodes) {
      out_graph->count = node_count;
      for (uint32_t i = 0; i < node_count; i++) {
        snprintf(out_graph->nodes[i].path, TMT_MAX_PATH, "%s", nodes[i].path);
        out_graph->nodes[i].dep_count = nodes[i].dep_count;
        memcpy(out_graph->nodes[i].deps, nodes[i].deps, nodes[i].dep_count * sizeof(uint32_t));
      }
    }
  }
  free(nodes);
  return out_count;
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
  char inc_dirs[TMT_MAX_INCLUDES + TMT_MAX_FILES][TMT_MAX_PATH];
  uint32_t inc_count = 0;
  for (uint32_t i = 0; i < cfg->include_count; i++) {
    add_unique_include(inc_dirs, &inc_count, TMT_MAX_INCLUDES + TMT_MAX_FILES, cfg->includes[i]);
  }
  for (uint32_t i = 0; i < file_count; i++) {
    char fd[TMT_MAX_PATH];
    dir_name_copy(files[i], fd, sizeof(fd));
    add_unique_include(inc_dirs, &inc_count, TMT_MAX_INCLUDES + TMT_MAX_FILES, fd);
  }

  /* Also scan include directories for sibling .fst modules so single-file targets discover callers */
  char (*all_fst)[TMT_MAX_PATH] = (char (*)[TMT_MAX_PATH])calloc(TMT_MAX_FILES, TMT_MAX_PATH);
  if (!all_fst) {
    snprintf(err, err_cap, "out of memory collecting modules for --check-dependents");
    return false;
  }
  uint32_t all_count = 0;
  bool overflow = false;
  for (uint32_t i = 0; i < file_count && all_count < TMT_MAX_FILES; i++) {
    char rp[PATH_MAX];
    const char *norm = resolve_abs_path(files[i], rp, sizeof(rp));
    bool dup = false;
    for (uint32_t k = 0; k < all_count; k++) {
      if (strcmp(all_fst[k], norm) == 0) { dup = true; break; }
    }
    if (!dup) snprintf(all_fst[all_count++], TMT_MAX_PATH, "%s", norm);
  }
  for (uint32_t i = 0; i < inc_count && !overflow; i++) {
    DIR *d = opendir(inc_dirs[i]);
    if (!d) continue;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      if (ent->d_name[0] == '.' || !ends_with_str(ent->d_name, ".fst")) continue;
      char full[TMT_MAX_PATH];
      snprintf(full, sizeof(full), "%s/%s", inc_dirs[i], ent->d_name);
      char rp[PATH_MAX];
      const char *norm = resolve_abs_path(full, rp, sizeof(rp));
      bool dup = false;
      for (uint32_t k = 0; k < all_count; k++) {
        if (strcmp(all_fst[k], norm) == 0) { dup = true; break; }
      }
      if (!dup) {
        if (all_count < TMT_MAX_FILES) {
          snprintf(all_fst[all_count++], TMT_MAX_PATH, "%s", norm);
        } else {
          overflow = true;
          break;
        }
      }
    }
    closedir(d);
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
  free(all_fst);
  if (n == 0 || !out_graph || out_graph->count == 0) {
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

bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const char *cache_dir,
                                    double *max_file_sec,
                                    tmt_dep_graph *out_graph,
                                    tmt_baseline_timing *timings_out, size_t max_timings,
                                    size_t *timing_count_out,
                                    int *abnormal_kind_out,
                                    char *err, size_t err_cap) {
  if (max_file_sec) *max_file_sec = 0.0;
  if (out_graph) { out_graph->nodes = NULL; out_graph->count = 0; }
  if (timing_count_out) *timing_count_out = 0;
  if (abnormal_kind_out) *abnormal_kind_out = 0;
  if (!tmt_mkdir_p(cache_dir)) {
    snprintf(err, err_cap, "failed to create baseline cache dir '%s'", cache_dir);
    return false;
  }

  /* Keep the module lists off the stack for native Windows builds. */
  uint32_t inc_capacity = cfg->include_count + file_count;
  char (*inc_dirs)[TMT_MAX_PATH] = calloc(inc_capacity ? inc_capacity : 1, sizeof(*inc_dirs));
  char (*build_order)[TMT_MAX_PATH] = calloc(TMT_MAX_FILES, sizeof(*build_order));
  bool ok = false;
  if (!inc_dirs || !build_order) {
    snprintf(err, err_cap, "out of memory preparing the baseline module list");
    goto done;
  }
  uint32_t inc_count = 0;
  for (uint32_t i = 0; i < cfg->include_count; i++) {
    add_unique_include(inc_dirs, &inc_count, inc_capacity, cfg->includes[i]);
  }
  for (uint32_t i = 0; i < file_count; i++) {
    char fd[TMT_MAX_PATH];
    dir_name_copy(files[i], fd, sizeof(fd));
    add_unique_include(inc_dirs, &inc_count, inc_capacity, fd);
  }

  /* Resolve local dependencies in topological order so sibling .checked files are cached! */
  int dep_abnormal = 0;
  char dep_err[512] = "";
  uint32_t build_count = collect_topo_deps(cfg, files, file_count, inc_dirs, inc_count,
                                           build_order, TMT_MAX_FILES, out_graph,
                                           &dep_abnormal, dep_err, sizeof(dep_err));
  if (dep_abnormal != 0) {
    if (abnormal_kind_out) *abnormal_kind_out = dep_abnormal;
    snprintf(err, err_cap, "%s", dep_err[0] ? dep_err : "F* dependency discovery failed abnormally");
    goto done;
  }
  if (build_count == 0) {
    for (uint32_t i = 0; i < file_count; i++) {
      snprintf(build_order[build_count++], TMT_MAX_PATH, "%s", files[i]);
    }
  }

  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc = split_extra_args(cfg->fstar_args, extra_storage, sizeof(extra_storage), extra_argv, 32);

  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);
  bool explicit_rlimit = false;
  for (int j = 0; j < extra_argc; j++) {
    if (strcmp(extra_argv[j], "--z3rlimit") == 0) explicit_rlimit = true;
  }

  for (uint32_t i = 0; i < build_count; i++) {
    char *argv[136];
    int argc = 0;
    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
    argv[argc++] = "--cache_checked_modules";
    argv[argc++] = "--cache_dir";
    argv[argc++] = (char *)cache_dir;
    if (!explicit_rlimit) {
      argv[argc++] = "--z3rlimit";
      argv[argc++] = rlimit_buf;
    }
    for (uint32_t j = 0; j < inc_count && argc < 100; j++) {
      argv[argc++] = "--include";
      argv[argc++] = inc_dirs[j];
    }
    for (int j = 0; j < extra_argc; j++) {
      argv[argc++] = extra_argv[j];
    }
    argv[argc++] = build_order[i];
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
    int rc = tmt_run_cmd_timeout(argv, NULL, base_to, cfg->kill_grace_sec,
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
      if (abnormal_kind_out && tmt_rc_is_signal_or_crash(rc)) *abnormal_kind_out = 2;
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
  free(inc_dirs);
  return ok;
}

static bool copy_checked_except(const char *src_cache, const char *dst_cache, const char *skip_checked) {
  if (!tmt_mkdir_p(dst_cache)) return false;
  char abs_src[PATH_MAX];
  const char *norm_src = resolve_abs_path(src_cache, abs_src, sizeof(abs_src));
#ifdef _WIN32
  char pat[TMT_MAX_PATH];
  snprintf(pat, sizeof(pat), "%s\\*", norm_src);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    if (fd.cFileName[0] == '.') continue;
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
    if (ent->d_name[0] == '.') continue;
    if (skip_checked && strcmp(ent->d_name, skip_checked) == 0) continue;
    char src[TMT_MAX_PATH], dst[TMT_MAX_PATH];
    snprintf(src, sizeof(src), "%s/%s", norm_src, ent->d_name);
    snprintf(dst, sizeof(dst), "%s/%s", dst_cache, ent->d_name);
    if (symlink(src, dst) != 0) {
      if (!tmt_copy_file(src, dst)) { closedir(d); return false; }
    }
  }
  closedir(d);
  return true;
#endif
}

static int invoke_fstar_trial(const tmt_config *cfg,
                              const char *mut_path,
                              const char *wcache_dir,
                              char inc_dirs[][TMT_MAX_PATH], uint32_t inc_count,
                              char **extra_argv, int extra_argc,
                              const char *admit_target,
                              bool write_checked,
                              bool *timed_out,
                              bool *grace_escalated,
                              char *err_buf, size_t err_cap) {
  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);

  char *argv[136];
  int argc = 0;
  argv[argc++] = (char *)cfg->fstar_exe;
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
  for (uint32_t j = 0; j < inc_count && argc < 100; j++) {
    argv[argc++] = "--include";
    argv[argc++] = inc_dirs[j];
  }
  for (int j = 0; j < extra_argc; j++) {
    argv[argc++] = extra_argv[j];
  }
  argv[argc++] = (char *)mut_path;
  argv[argc] = NULL;

  return tmt_run_cmd_timeout_ex(argv, NULL, cfg->timeout_sec, cfg->kill_grace_sec,
                                timed_out, grace_escalated, err_buf, err_cap);
}

static uint32_t collect_reverse_dependents(const tmt_dep_graph *g, const char *mut_file,
                                           uint32_t *out_indices, uint32_t max_out,
                                           bool *overflow_out) {
  if (overflow_out) *overflow_out = false;
  if (!g || !g->nodes || g->count == 0) return 0;
  char rp[PATH_MAX];
  const char *norm_mut = resolve_abs_path(mut_file, rp, sizeof(rp));
  uint32_t root = UINT32_MAX;
  for (uint32_t i = 0; i < g->count; i++) {
    if (strcmp(g->nodes[i].path, norm_mut) == 0) { root = i; break; }
  }
  if (root == UINT32_MAX) return 0;

  bool *affected = (bool *)calloc(g->count, sizeof(bool));
  if (!affected) return 0;
  affected[root] = true;
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t i = 0; i < g->count; i++) {
      if (affected[i]) continue;
      for (uint32_t j = 0; j < g->nodes[i].dep_count; j++) {
        uint32_t d = g->nodes[i].deps[j];
        if (d < g->count && affected[d]) {
          affected[i] = true;
          changed = true;
          break;
        }
      }
    }
  }

  /* Emit affected nodes (excluding root) in topological order: dependencies before dependents */
  int *state = (int *)calloc(g->count, sizeof(int));
  uint32_t out_cnt = 0;
  if (state) {
    uint32_t stack[512];
    uint32_t sp = 0;
    for (uint32_t s = 0; s < g->count; s++) {
      if (!affected[s] || s == root || state[s] != 0) continue;
      stack[sp++] = s;
      while (sp > 0) {
        uint32_t u = stack[sp - 1];
        if (state[u] == 2) { sp--; continue; }
        if (state[u] == 1) {
          state[u] = 2;
          sp--;
          if (u != root) {
            if (out_cnt < max_out) out_indices[out_cnt++] = u;
            else if (overflow_out) *overflow_out = true;
          }
          continue;
        }
        state[u] = 1;
        for (uint32_t j = 0; j < g->nodes[u].dep_count; j++) {
          uint32_t v = g->nodes[u].deps[j];
          if (v < g->count && affected[v] && v != root && state[v] == 0 && sp < 512) {
            stack[sp++] = v;
          }
        }
      }
    }
    free(state);
  }
  free(affected);
  return out_cnt;
}

uint32_t tmt_fstar_count_reverse_dependents(const tmt_dep_graph *g, const char *mut_file) {
  uint32_t tmp[256];
  return collect_reverse_dependents(g, mut_file, tmp, 256, NULL);
}

static bool format_fstar_infra_rc(int rc, const char *dep_base, char *detail, size_t detail_cap) {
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

  const char *fname = base_name(m->file);

  /* Reuse worker symlink cache across mutants of the same file (zero rm -rf / opendir overhead!) */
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
    if (!copy_checked_except(baseline_cache_dir, wcache_dir, skip_checked)) {
      snprintf(detail, detail_cap, "failed to prepare worker cache from '%s'", baseline_cache_dir);
      return false;
    }
    tmt_write_file(marker_path, fname, strlen(fname));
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

  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc = split_extra_args(cfg->fstar_args, extra_storage, sizeof(extra_storage), extra_argv, 32);

  /* Deduplicated include dirs with overlay_dir first */
  char inc_dirs[TMT_MAX_INCLUDES + 4][TMT_MAX_PATH];
  uint32_t inc_count = 0;
  add_unique_include(inc_dirs, &inc_count, TMT_MAX_INCLUDES + 4, overlay_dir);
  char file_dir[TMT_MAX_PATH];
  dir_name_copy(m->file, file_dir, sizeof(file_dir));
  add_unique_include(inc_dirs, &inc_count, TMT_MAX_INCLUDES + 4, file_dir);
  for (uint32_t j = 0; j < cfg->include_count; j++) {
    add_unique_include(inc_dirs, &inc_count, TMT_MAX_INCLUDES + 4, cfg->includes[j]);
  }

  char err_buf[512];
  int rc = 0;

  uint32_t dep_indices[256];
  uint32_t dep_count = 0;
  bool dep_overflow = false;
  if (cfg->check_dependents && dep_graph && dep_graph->count > 0) {
    dep_count = collect_reverse_dependents(dep_graph, m->file, dep_indices, 256, &dep_overflow);
    if (dep_overflow) {
      snprintf(detail, detail_cap, "reverse dependent count exceeded limit (256) for --check-dependents");
      return false;
    }
  }

  /* Sound 2-stage proof oracle:
     Stage 1 checks only the enclosing binding via `--admit_except Module.fn`.
     If Stage 1 rejects -> mathematically guaranteed PROOF_KILLED (no Stage 2 needed!).
     If Stage 1 accepts and not `--fast-fn` -> Stage 2 confirms against full module! */
  if (!cfg->no_fast_stage && m->module_name[0] && m->enclosing_fn[0]) {
    char admit_target[256];
    snprintf(admit_target, sizeof(admit_target), "%s.%s", m->module_name, m->enclosing_fn);
    rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, inc_dirs, inc_count,
                            extra_argv, extra_argc, admit_target, false,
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
      if (abnormal_signal && tmt_rc_is_signal_or_crash(rc)) *abnormal_signal = true;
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

  /* Stage 2 (or single-stage when --no-fast-stage): full-module verification */
  rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, inc_dirs, inc_count,
                          extra_argv, extra_argc, NULL, dep_count > 0,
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
    if (abnormal_signal && tmt_rc_is_signal_or_crash(rc)) *abnormal_signal = true;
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
    /* Invalidate worker cache marker because we write mutated .checked files into wcache_dir */
    remove(marker_path);

    /* Stage dependent modules (and sibling local deps) into overlay_dir so F* resolves
       the mutated module instead of the unmodified original in file_dir! */
    char dep_inc_dirs[TMT_MAX_INCLUDES + 4][TMT_MAX_PATH];
    uint32_t dep_inc_count = 0;
    add_unique_include(dep_inc_dirs, &dep_inc_count, TMT_MAX_INCLUDES + 4, overlay_dir);
    char norm_file_dir[PATH_MAX];
    const char *orig_dir_abs = resolve_abs_path(file_dir, norm_file_dir, sizeof(norm_file_dir));
    for (uint32_t j = 0; j < cfg->include_count; j++) {
      char rj[PATH_MAX];
      const char *inc_abs = resolve_abs_path(cfg->includes[j], rj, sizeof(rj));
      if (strcmp(inc_abs, orig_dir_abs) != 0) {
        add_unique_include(dep_inc_dirs, &dep_inc_count, TMT_MAX_INCLUDES + 4, cfg->includes[j]);
      }
    }

    /* Link/copy all other local graph modules into overlay_dir (never overwriting mutated fname) */
    for (uint32_t gi = 0; gi < dep_graph->count; gi++) {
      const char *gp = dep_graph->nodes[gi].path;
      const char *gb = base_name(gp);
      if (strcmp(gb, fname) == 0) continue;
      char dst_gp[TMT_MAX_PATH];
      snprintf(dst_gp, sizeof(dst_gp), "%s/%s", overlay_dir, gb);
      remove(dst_gp);
#ifdef _WIN32
      tmt_copy_file(gp, dst_gp);
#else
      if (symlink(gp, dst_gp) != 0) tmt_copy_file(gp, dst_gp);
#endif
    }

    for (uint32_t di = 0; di < dep_count; di++) {
      const char *dep_path = dep_graph->nodes[dep_indices[di]].path;
      const char *dep_base = base_name(dep_path);
      char stale_chk[TMT_MAX_PATH];
      snprintf(stale_chk, sizeof(stale_chk), "%s/%s.checked", wcache_dir, dep_base);
      remove(stale_chk);
    }
    for (uint32_t di = 0; di < dep_count; di++) {
      const char *dep_path = dep_graph->nodes[dep_indices[di]].path;
      const char *dep_base = base_name(dep_path);
      char staged_dep[TMT_MAX_PATH];
      snprintf(staged_dep, sizeof(staged_dep), "%s/%s", overlay_dir, dep_base);
      rc = invoke_fstar_trial(cfg, staged_dep, wcache_dir, dep_inc_dirs, dep_inc_count,
                              extra_argv, extra_argc, NULL, (di + 1 < dep_count),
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
        if (abnormal_signal && tmt_rc_is_signal_or_crash(rc)) *abnormal_signal = true;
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
