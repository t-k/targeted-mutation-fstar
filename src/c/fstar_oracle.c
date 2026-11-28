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
#include <fcntl.h>
#include <sys/wait.h>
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

static bool ends_with_str(const char *s, const char *suf) {
  size_t sl = strlen(s), sufl = strlen(suf);
  return sl >= sufl && strcmp(s + sl - sufl, suf) == 0;
}
#endif

/* Discover local project .fst dependencies in topological order using `fstar.exe --dep full`. */
static uint32_t collect_topo_deps(const tmt_config *cfg,
                                  char target_files[][TMT_MAX_PATH], uint32_t target_count,
                                  char inc_dirs[][TMT_MAX_PATH], uint32_t inc_count,
                                  char ordered[][TMT_MAX_PATH], uint32_t max_ordered) {
#ifdef _WIN32
  (void)cfg; (void)target_files; (void)target_count; (void)inc_dirs; (void)inc_count;
  (void)ordered; (void)max_ordered;
  return 0;
#else
  int pfd[2];
  if (pipe(pfd) != 0) return 0;
  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]); close(pfd[1]);
    return 0;
  }
  if (pid == 0) {
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    close(pfd[1]);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDERR_FILENO);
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
  close(pfd[1]);

  typedef struct {
    char path[TMT_MAX_PATH];
    uint32_t deps[64];
    uint32_t dep_count;
    int state;
  } dep_node;

  const uint32_t max_nodes = 512;
  dep_node *nodes = (dep_node *)calloc(max_nodes, sizeof(dep_node));
  uint32_t node_count = 0;

  FILE *fp = fdopen(pfd[0], "r");
  if (fp && nodes) {
    char line[8192];
    while (fgets(line, sizeof(line), fp)) {
      char *colon = strchr(line, ':');
      if (!colon) continue;
      *colon = '\0';
      char *lhs = line;
      while (*lhs && isspace((unsigned char)*lhs)) lhs++;
      char *lhs_end = lhs + strlen(lhs);
      while (lhs_end > lhs && isspace((unsigned char)lhs_end[-1])) *--lhs_end = '\0';
      if (!ends_with_str(lhs, ".fst.checked")) continue;

      char mod_fst[TMT_MAX_PATH];
      size_t mlen = strlen(lhs) - 8;
      if (mlen >= sizeof(mod_fst)) continue;
      memcpy(mod_fst, lhs, mlen);
      mod_fst[mlen] = '\0';
      if (!tmt_file_exists(mod_fst) || !is_under_any_dir(mod_fst, inc_dirs, inc_count)) continue;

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
      if (mod_idx == UINT32_MAX) continue;

      char *p = colon + 1;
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
        if (strcmp(norm_dep, norm_mod) == 0) continue;

        uint32_t dep_idx = UINT32_MAX;
        for (uint32_t i = 0; i < node_count; i++) {
          if (strcmp(nodes[i].path, norm_dep) == 0) { dep_idx = i; break; }
        }
        if (dep_idx == UINT32_MAX && node_count < max_nodes) {
          dep_idx = node_count++;
          snprintf(nodes[dep_idx].path, TMT_MAX_PATH, "%s", norm_dep);
        }
        if (dep_idx != UINT32_MAX && nodes[mod_idx].dep_count < 64) {
          nodes[mod_idx].deps[nodes[mod_idx].dep_count++] = dep_idx;
        }
      }
    }
    fclose(fp);
  } else {
    close(pfd[0]);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    free(nodes);
    return 0;
  }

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
  free(nodes);
  return out_count;
#endif
}

bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const char *cache_dir,
                                    double *max_file_sec,
                                    char *err, size_t err_cap) {
  if (max_file_sec) *max_file_sec = 0.0;
  if (!tmt_mkdir_p(cache_dir)) {
    snprintf(err, err_cap, "failed to create baseline cache dir '%s'", cache_dir);
    return false;
  }

  /* Collect deduplicated include directories */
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

  /* Resolve local dependencies in topological order so sibling .checked files are cached! */
  char build_order[TMT_MAX_FILES][TMT_MAX_PATH];
  uint32_t build_count = collect_topo_deps(cfg, files, file_count, inc_dirs, inc_count,
                                           build_order, TMT_MAX_FILES);
  if (build_count == 0) {
    for (uint32_t i = 0; i < file_count; i++) {
      snprintf(build_order[build_count++], TMT_MAX_PATH, "%s", files[i]);
    }
  }

  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc = split_extra_args(cfg->fstar_args, extra_storage, sizeof(extra_storage), extra_argv, 32);

  for (uint32_t i = 0; i < build_count; i++) {
    char *argv[128];
    int argc = 0;
    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
    argv[argc++] = "--cache_checked_modules";
    argv[argc++] = "--cache_dir";
    argv[argc++] = (char *)cache_dir;
    for (uint32_t j = 0; j < inc_count && argc < 100; j++) {
      argv[argc++] = "--include";
      argv[argc++] = inc_dirs[j];
    }
    for (int j = 0; j < extra_argc && argc < 120; j++) {
      argv[argc++] = extra_argv[j];
    }
    argv[argc++] = build_order[i];
    argv[argc] = NULL;

    double t0 = tmt_now_ms();
    bool timed_out = false;
    char fstar_err[512];
    int rc = tmt_run_cmd_timeout(argv, NULL, cfg->timeout_sec * 6, cfg->kill_grace_sec,
                                 &timed_out, fstar_err, sizeof(fstar_err));
    double elapsed_sec = (tmt_now_ms() - t0) / 1000.0;
    if (max_file_sec && elapsed_sec > *max_file_sec) *max_file_sec = elapsed_sec;

    if (timed_out) {
      snprintf(err, err_cap, "baseline verification timed out on %s", build_order[i]);
      return false;
    }
    if (rc != 0) {
      snprintf(err, err_cap, "baseline verification failed on %s (exit %d): %.200s",
               build_order[i], rc, fstar_err);
      return false;
    }
  }
  return true;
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
                              bool *timed_out,
                              char *err_buf, size_t err_cap) {
  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);

  char *argv[128];
  int argc = 0;
  argv[argc++] = (char *)cfg->fstar_exe;
  if (!admit_target || !admit_target[0]) {
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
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
  for (int j = 0; j < extra_argc && argc < 120; j++) {
    argv[argc++] = extra_argv[j];
  }
  argv[argc++] = (char *)mut_path;
  argv[argc] = NULL;

  return tmt_run_cmd_timeout(argv, NULL, cfg->timeout_sec, cfg->kill_grace_sec,
                             timed_out, err_buf, err_cap);
}

bool tmt_fstar_check_mutant(const tmt_config *cfg,
                            const tmt_mutant *m,
                            const char *src_bytes, size_t src_len,
                            const char *baseline_cache_dir,
                            const char *worker_dir,
                            bool *proof_passed, bool *timed_out,
                            char *detail, size_t detail_cap) {
  *proof_passed = false;
  *timed_out = false;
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

  /* Sound 2-stage proof oracle:
     Stage 1 checks only the enclosing binding via `--admit_except Module.fn`.
     If Stage 1 rejects -> mathematically guaranteed PROOF_KILLED (no Stage 2 needed!).
     If Stage 1 accepts and not `--fast-fn` -> Stage 2 confirms against full module! */
  if (!cfg->no_fast_stage && m->module_name[0] && m->enclosing_fn[0]) {
    char admit_target[256];
    snprintf(admit_target, sizeof(admit_target), "%s.%s", m->module_name, m->enclosing_fn);
    rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, inc_dirs, inc_count,
                            extra_argv, extra_argc, admit_target,
                            timed_out, err_buf, sizeof(err_buf));
    if (*timed_out) {
      snprintf(detail, detail_cap, "F* verification timed out after %us", cfg->timeout_sec);
      return true;
    }
    if (rc < 0 || rc >= 126) {
      snprintf(detail, detail_cap, "F* process crashed or failed to launch (rc=%d)", rc);
      return false;
    }
    if (rc != 0) {
      *proof_passed = false;
      char *nl = strchr(err_buf, '\n');
      if (nl) *nl = '\0';
      snprintf(detail, detail_cap, "%.200s", err_buf[0] ? err_buf : "F* verification rejected mutant");
      return true;
    }
    if (cfg->fast_fn) {
      *proof_passed = true;
      snprintf(detail, detail_cap, "F* proof accepted mutant (--fast-fn)");
      return true;
    }
  }

  /* Stage 2 (or single-stage when --no-fast-stage): full-module verification */
  rc = invoke_fstar_trial(cfg, mut_path, wcache_dir, inc_dirs, inc_count,
                          extra_argv, extra_argc, NULL,
                          timed_out, err_buf, sizeof(err_buf));
  if (*timed_out) {
    snprintf(detail, detail_cap, "F* verification timed out after %us", cfg->timeout_sec);
    return true;
  }
  if (rc < 0 || rc >= 126) {
    snprintf(detail, detail_cap, "F* process crashed or failed to launch (rc=%d)", rc);
    return false;
  }
  if (rc == 0) {
    *proof_passed = true;
    snprintf(detail, detail_cap, "F* proof accepted mutant");
  } else {
    *proof_passed = false;
    char *nl = strchr(err_buf, '\n');
    if (nl) *nl = '\0';
    snprintf(detail, detail_cap, "%.200s", err_buf[0] ? err_buf : "F* verification rejected mutant");
  }
  return true;
}
