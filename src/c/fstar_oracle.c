#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const char *cache_dir,
                                    char *err, size_t err_cap) {
  if (!tmt_mkdir_p(cache_dir)) {
    snprintf(err, err_cap, "failed to create baseline cache dir '%s'", cache_dir);
    return false;
  }

  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc = split_extra_args(cfg->fstar_args, extra_storage, sizeof(extra_storage), extra_argv, 32);

  for (uint32_t i = 0; i < file_count; i++) {
    char *argv[128];
    int argc = 0;
    char file_dir[TMT_MAX_PATH];
    dir_name_copy(files[i], file_dir, sizeof(file_dir));

    argv[argc++] = (char *)cfg->fstar_exe;
    argv[argc++] = "--report_assumes";
    argv[argc++] = "error";
    argv[argc++] = "--cache_checked_modules";
    argv[argc++] = "--cache_dir";
    argv[argc++] = (char *)cache_dir;
    argv[argc++] = "--include";
    argv[argc++] = file_dir;
    for (uint32_t j = 0; j < cfg->include_count && argc < 100; j++) {
      argv[argc++] = "--include";
      argv[argc++] = (char *)cfg->includes[j];
    }
    for (int j = 0; j < extra_argc && argc < 120; j++) {
      argv[argc++] = extra_argv[j];
    }
    argv[argc++] = files[i];
    argv[argc] = NULL;

    bool timed_out = false;
    char fstar_err[512];
    int rc = tmt_run_cmd_timeout(argv, NULL, cfg->timeout_sec * 4, &timed_out, fstar_err, sizeof(fstar_err));
    if (timed_out) {
      snprintf(err, err_cap, "baseline verification timed out on %s", files[i]);
      return false;
    }
    if (rc != 0) {
      snprintf(err, err_cap, "baseline verification failed on %s (exit %d): %.200s",
               files[i], rc, fstar_err);
      return false;
    }
  }
  return true;
}

static bool copy_checked_except(const char *src_cache, const char *dst_cache, const char *skip_checked) {
  if (!tmt_mkdir_p(dst_cache)) return false;
  DIR *d = opendir(src_cache);
  if (!d) return false;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.') continue;
    if (skip_checked && strcmp(ent->d_name, skip_checked) == 0) continue;
    char src[TMT_MAX_PATH], dst[TMT_MAX_PATH];
    snprintf(src, sizeof(src), "%s/%s", src_cache, ent->d_name);
    snprintf(dst, sizeof(dst), "%s/%s", dst_cache, ent->d_name);
    /* Symlink read-only sibling .checked files for O(1) worker setup */
    if (symlink(src, dst) != 0) {
      tmt_copy_file(src, dst);
    }
  }
  closedir(d);
  return true;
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

  tmt_rm_rf(worker_dir);
  char overlay_dir[TMT_MAX_PATH], wcache_dir[TMT_MAX_PATH];
  snprintf(overlay_dir, sizeof(overlay_dir), "%s/src", worker_dir);
  snprintf(wcache_dir, sizeof(wcache_dir), "%s/cache", worker_dir);
  if (!tmt_mkdir_p(overlay_dir) || !tmt_mkdir_p(wcache_dir)) return false;

  const char *fname = base_name(m->file);
  char skip_checked[TMT_MAX_PATH];
  snprintf(skip_checked, sizeof(skip_checked), "%s.checked", fname);
  copy_checked_except(baseline_cache_dir, wcache_dir, skip_checked);

  /* Apply byte-exact mutation into isolated overlay file */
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

  char rlimit_buf[32];
  snprintf(rlimit_buf, sizeof(rlimit_buf), "%u", cfg->z3rlimit);

  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc = split_extra_args(cfg->fstar_args, extra_storage, sizeof(extra_storage), extra_argv, 32);

  char file_dir[TMT_MAX_PATH];
  dir_name_copy(m->file, file_dir, sizeof(file_dir));

  char *argv[128];
  int argc = 0;
  argv[argc++] = (char *)cfg->fstar_exe;
  argv[argc++] = "--report_assumes";
  argv[argc++] = "error";
  argv[argc++] = "--z3rlimit";
  argv[argc++] = rlimit_buf;
  argv[argc++] = "--cache_dir";
  argv[argc++] = wcache_dir;
  argv[argc++] = "--include";
  argv[argc++] = overlay_dir;
  argv[argc++] = "--include";
  argv[argc++] = file_dir;
  for (uint32_t j = 0; j < cfg->include_count && argc < 100; j++) {
    argv[argc++] = "--include";
    argv[argc++] = (char *)cfg->includes[j];
  }
  for (int j = 0; j < extra_argc && argc < 120; j++) {
    argv[argc++] = extra_argv[j];
  }
  argv[argc++] = mut_path;
  argv[argc] = NULL;

  char err_buf[512];
  int rc = tmt_run_cmd_timeout(argv, NULL, cfg->timeout_sec, timed_out, err_buf, sizeof(err_buf));
  if (*timed_out) {
    snprintf(detail, detail_cap, "F* verification timed out after %us", cfg->timeout_sec);
    return true;
  }
  if (rc < 0 || rc == 127) {
    snprintf(detail, detail_cap, "failed to launch F* executable '%s' (rc=%d)", cfg->fstar_exe, rc);
    return false;
  }
  if (rc == 0) {
    *proof_passed = true;
    snprintf(detail, detail_cap, "F* proof accepted mutant");
  } else {
    *proof_passed = false;
    /* Extract first error line if present */
    char *nl = strchr(err_buf, '\n');
    if (nl) *nl = '\0';
    snprintf(detail, detail_cap, "%.200s", err_buf[0] ? err_buf : "F* verification rejected mutant");
  }
  return true;
}
