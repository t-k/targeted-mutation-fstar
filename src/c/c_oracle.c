#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

static bool normalize_rel_path(const char *root, const char *file, char *out, size_t cap) {
#ifdef _WIN32
  char real_root[TMT_MAX_PATH], real_file[TMT_MAX_PATH];
  if (_fullpath(real_root, root, sizeof(real_root)) && _fullpath(real_file, file, sizeof(real_file))) {
    size_t rlen = strlen(real_root);
    if (_strnicmp(real_file, real_root, rlen) == 0 &&
        (real_file[rlen] == '\\' || real_file[rlen] == '/')) {
      snprintf(out, cap, "%s", real_file + rlen + 1);
      for (char *p = out; *p; p++) { if (*p == '\\') *p = '/'; }
      return true;
    }
    return false;
  }
#else
  char real_root[PATH_MAX], real_file[PATH_MAX];
  if (realpath(root, real_root) && realpath(file, real_file)) {
    size_t rlen = strlen(real_root);
    if (strncmp(real_file, real_root, rlen) == 0 && real_file[rlen] == '/') {
      snprintf(out, cap, "%s", real_file + rlen + 1);
      return true;
    }
    return false;
  }
#endif
  const char *rel = file;
  if (strncmp(rel, "./", 2) == 0 || strncmp(rel, ".\\", 2) == 0) rel += 2;
  if (rel[0] == '/' || rel[0] == '\\') return false;
  snprintf(out, cap, "%s", rel);
  for (char *p = out; *p; p++) { if (*p == '\\') *p = '/'; }
  return true;
}

static bool c_dir_name_eq(const char *a, const char *b) {
#ifdef _WIN32
  return _stricmp(a, b) == 0;
#else
  return strcmp(a, b) == 0;
#endif
}

static bool should_skip_workspace_dir(const char *name, int depth) {
  if (c_dir_name_eq(name, ".git") || c_dir_name_eq(name, ".worktree") ||
      c_dir_name_eq(name, ".claude") || c_dir_name_eq(name, ".lake") ||
      c_dir_name_eq(name, "node_modules")) {
    return true;
  }
  if (depth == 0 &&
      (c_dir_name_eq(name, "build") || c_dir_name_eq(name, "docs.local") ||
       c_dir_name_eq(name, "target"))) {
    return true;
  }
  return false;
}

static bool path_is_same_or_inside(const char *candidate, const char *skip_dir) {
  if (!candidate || !candidate[0] || !skip_dir || !skip_dir[0]) return false;
#ifdef _WIN32
  char rc[TMT_MAX_PATH], rs[TMT_MAX_PATH];
  const char *nc = _fullpath(rc, candidate, sizeof(rc)) ? rc : candidate;
  const char *ns = _fullpath(rs, skip_dir, sizeof(rs)) ? rs : skip_dir;
  size_t sl = strlen(ns);
  return _strnicmp(nc, ns, sl) == 0 && (nc[sl] == '\0' || nc[sl] == '\\' || nc[sl] == '/');
#else
  char rc[PATH_MAX], rs[PATH_MAX];
  const char *nc = realpath(candidate, rc) ? rc : candidate;
  const char *ns = realpath(skip_dir, rs) ? rs : skip_dir;
  size_t sl = strlen(ns);
  return strncmp(nc, ns, sl) == 0 && (nc[sl] == '\0' || nc[sl] == '/');
#endif
}

static bool create_isolated_workspace_rec(const char *src_root, const char *dst_root,
                                          const char *skip_abs_dst,
                                          const char *rel_mut_file,
                                          const char *mut_data, size_t mut_len,
                                          bool *placed, int depth) {
  if (!tmt_mkdir_p(dst_root)) return false;
#ifdef _WIN32
  char pat[TMT_MAX_PATH];
  snprintf(pat, sizeof(pat), "%s\\*", src_root);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
    bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    size_t name_len = strlen(fd.cFileName);
    bool is_mut_ancestor = rel_mut_file[0] && strncmp(rel_mut_file, fd.cFileName, name_len) == 0 &&
                           rel_mut_file[name_len] == '/' && is_dir;
    if (is_dir && !is_mut_ancestor && should_skip_workspace_dir(fd.cFileName, depth)) continue;
    char src_item[TMT_MAX_PATH], dst_item[TMT_MAX_PATH];
    snprintf(src_item, sizeof(src_item), "%s\\%s", src_root, fd.cFileName);
    snprintf(dst_item, sizeof(dst_item), "%s\\%s", dst_root, fd.cFileName);
    if (is_dir && path_is_same_or_inside(src_item, skip_abs_dst)) continue;
    if (is_mut_ancestor) {
      if (!create_isolated_workspace_rec(src_item, dst_item, skip_abs_dst, rel_mut_file + name_len + 1,
                                         mut_data, mut_len, placed, depth + 1)) { FindClose(h); return false; }
    } else if (rel_mut_file[0] && strcmp(rel_mut_file, fd.cFileName) == 0) {
      if (!tmt_write_file(dst_item, mut_data, mut_len)) { FindClose(h); return false; }
      *placed = true;
    } else if (is_dir) {
      if (!create_isolated_workspace_rec(src_item, dst_item, skip_abs_dst, "", mut_data, mut_len, placed, depth + 1)) {
        FindClose(h); return false;
      }
    } else {
      if (!tmt_copy_file(src_item, dst_item)) { FindClose(h); return false; }
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  return true;
#else
  DIR *d = opendir(src_root);
  if (!d) return false;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

    char src_item[TMT_MAX_PATH], dst_item[TMT_MAX_PATH];
    snprintf(src_item, sizeof(src_item), "%s/%s", src_root, ent->d_name);
    snprintf(dst_item, sizeof(dst_item), "%s/%s", dst_root, ent->d_name);

    struct stat st;
    if (lstat(src_item, &st) != 0) continue;

    size_t name_len = strlen(ent->d_name);
    bool is_dir = S_ISDIR(st.st_mode);
    bool is_mut_ancestor = rel_mut_file[0] && strncmp(rel_mut_file, ent->d_name, name_len) == 0 &&
                           rel_mut_file[name_len] == '/' && is_dir;
    if (is_dir && !is_mut_ancestor && should_skip_workspace_dir(ent->d_name, depth)) {
      continue;
    }
    if (is_dir && path_is_same_or_inside(src_item, skip_abs_dst)) {
      continue;
    }
    if (is_mut_ancestor) {
      if (!create_isolated_workspace_rec(src_item, dst_item, skip_abs_dst, rel_mut_file + name_len + 1,
                                         mut_data, mut_len, placed, depth + 1)) {
        closedir(d);
        return false;
      }
    } else if (rel_mut_file[0] && strcmp(rel_mut_file, ent->d_name) == 0) {
      if (!tmt_write_file(dst_item, mut_data, mut_len)) {
        closedir(d);
        return false;
      }
      *placed = true;
    } else if (is_dir) {
      if (!create_isolated_workspace_rec(src_item, dst_item, skip_abs_dst, "", mut_data, mut_len, placed, depth + 1)) {
        closedir(d);
        return false;
      }
    } else if (S_ISREG(st.st_mode)) {
      if (!tmt_copy_file(src_item, dst_item)) {
        closedir(d);
        return false;
      }
    }
  }
  closedir(d);
  return true;
#endif
}

static bool create_isolated_workspace(const char *src_root, const char *dst_root,
                                      const char *rel_mut_file,
                                      const char *mut_data, size_t mut_len,
                                      bool *placed) {
  if (!tmt_mkdir_p(dst_root)) return false;
  char abs_dst[TMT_MAX_PATH];
#ifdef _WIN32
  if (!_fullpath(abs_dst, dst_root, sizeof(abs_dst))) snprintf(abs_dst, sizeof(abs_dst), "%s", dst_root);
#else
  char rp[PATH_MAX];
  if (realpath(dst_root, rp)) snprintf(abs_dst, sizeof(abs_dst), "%s", rp);
  else snprintf(abs_dst, sizeof(abs_dst), "%s", dst_root);
#endif
  return create_isolated_workspace_rec(src_root, dst_root, abs_dst, rel_mut_file, mut_data, mut_len, placed, 0);
}

bool tmt_test_uses_mutant_file(const tmt_config *cfg) {
  return cfg->test_mode == TMT_TEST_MUTANT_FILE ||
         (cfg->test_mode == TMT_TEST_AUTO && strstr(cfg->test_cmd, "TMT_MUTANT_FILE") != NULL);
}

static bool prepare_test_source(const tmt_config *cfg, const char *file,
                                const char *bytes, size_t len, const char *dir,
                                const char *direct_name, char *rel, char *path, char *workspace) {
  bool direct = tmt_test_uses_mutant_file(cfg);
  if (!normalize_rel_path(cfg->work_root, file, rel, TMT_MAX_PATH)) {
    if (!direct) return false;
    tmt_normalize_display_path(cfg->work_root, file, rel, TMT_MAX_PATH);
  }
  char prepared[TMT_MAX_PATH];
  if (direct) {
    int n = snprintf(prepared, sizeof(prepared), "%s/%s", dir, direct_name);
    if (n < 0 || n >= (int)sizeof(prepared) || !tmt_write_file(prepared, bytes, len)) return false;
  } else {
    int n = snprintf(workspace, TMT_MAX_PATH, "%s/workspace", dir);
    if (n < 0 || n >= TMT_MAX_PATH) return false;
    n = snprintf(prepared, sizeof(prepared), "%s/%s", workspace, rel);
    if (n < 0 || n >= (int)sizeof(prepared)) return false;
    tmt_rm_rf(workspace);
    bool placed = false;
    if (!create_isolated_workspace(cfg->work_root, workspace, rel, bytes, len, &placed) || !placed) return false;
  }
#ifdef _WIN32
  return _fullpath(path, prepared, TMT_MAX_PATH) != NULL;
#else
  char resolved[PATH_MAX];
  if (!realpath(prepared, resolved) || strlen(resolved) >= TMT_MAX_PATH) return false;
  snprintf(path, TMT_MAX_PATH, "%s", resolved);
  return true;
#endif
}

bool tmt_c_check_baseline_test_cmd(const tmt_config *cfg,
                                   const char *sample_file,
                                   const char *sample_bytes, size_t sample_len,
                                   const char *scratch_dir,
                                   tmt_baseline_timing *timing_out,
                                   int *abnormal_kind_out,
                                   char *err, size_t err_cap) {
  if (abnormal_kind_out) *abnormal_kind_out = 0;
  if (timing_out) memset(timing_out, 0, sizeof(*timing_out));
  if (!cfg->test_cmd[0]) return true;
  bool timed_out = false;
  int rc = 0;
  char cmd_err[512] = "";
  double t0 = tmt_now_ms();
  uint32_t base_to = cfg->baseline_timeout_sec > 0 ? cfg->baseline_timeout_sec : (cfg->timeout_sec * 2);
  char path[TMT_MAX_PATH], rel[TMT_MAX_PATH], workspace[TMT_MAX_PATH] = "";
  if (!prepare_test_source(cfg, sample_file, sample_bytes, sample_len, scratch_dir,
                           "baseline_unmutated.fst", rel, path, workspace)) {
    if (workspace[0]) tmt_rm_rf(workspace);
    snprintf(err, err_cap, "failed to prepare baseline source '%s' for --test-cmd", sample_file);
    return false;
  }
  rc = tmt_run_shell_mutant(cfg->test_cmd, workspace[0] ? workspace : cfg->work_root,
                            path, rel, base_to, cfg->kill_grace_sec, &timed_out, NULL,
                            cmd_err, sizeof(cmd_err));
  if (workspace[0]) tmt_rm_rf(workspace);
  double elapsed_ms = tmt_now_ms() - t0;
  if (timing_out) {
    snprintf(timing_out->file, sizeof(timing_out->file), "--test-cmd");
    timing_out->duration_ms = elapsed_ms;
    snprintf(timing_out->status, sizeof(timing_out->status), "%s",
             timed_out ? "timeout" : (rc == 0 ? "ok" : "failed"));
  }
  if (timed_out) {
    if (abnormal_kind_out) *abnormal_kind_out = 1;
    snprintf(err, err_cap, "baseline --test-cmd timed out after %us before mutation analysis (increase with --baseline-timeout SEC)",
             base_to);
    return false;
  }
  if (rc != 0) {
    if (abnormal_kind_out && rc != -1) {
      *abnormal_kind_out = tmt_shell_rc_is_signal_or_crash(rc) ? 2 : 3;
    }
    char excerpt[208] = "";
    tmt_extract_stderr_excerpt(cmd_err, excerpt, sizeof(excerpt));
    if (excerpt[0]) {
      snprintf(err, err_cap, "baseline --test-cmd failed (exit %d) on unmodified source: %s", rc, excerpt);
    } else {
      snprintf(err, err_cap, "baseline --test-cmd failed (exit %d) on unmodified source", rc);
    }
    if (err_cap > 0) tmt_utf8_truncate_inplace(err, err_cap - 1);
    return false;
  }
  if (cfg->sanity_check_test_cmd) {
    static const char invalid_tail[] = "\nlet =\n";
    if (sample_len > SIZE_MAX - sizeof(invalid_tail)) {
      snprintf(err, err_cap, "source too large for --sanity-check-test-cmd");
      return false;
    }
    char *invalid = malloc(sample_len + sizeof(invalid_tail));
    if (!invalid) {
      snprintf(err, err_cap, "out of memory for --sanity-check-test-cmd");
      return false;
    }
    memcpy(invalid, sample_bytes, sample_len);
    memcpy(invalid + sample_len, invalid_tail, sizeof(invalid_tail));
    bool prepared = prepare_test_source(cfg, sample_file, invalid, sample_len + sizeof(invalid_tail) - 1,
                                        scratch_dir, "baseline_unmutated.fst", rel, path, workspace);
    free(invalid);
    rc = prepared ? tmt_run_shell_mutant(cfg->test_cmd, workspace[0] ? workspace : cfg->work_root,
                                        path, rel, base_to, cfg->kill_grace_sec, &timed_out, NULL,
                                        cmd_err, sizeof(cmd_err)) : -1;
    if (workspace[0]) tmt_rm_rf(workspace);
    bool crashed = tmt_shell_rc_is_signal_or_crash(rc);
    bool abnormal = rc < 0 || rc == 126 || rc == 127 || rc == 9009 || crashed;
    if (timing_out) {
      timing_out->duration_ms = tmt_now_ms() - t0;
      snprintf(timing_out->status, sizeof(timing_out->status), "%s",
               timed_out ? "timeout" : (abnormal || rc == 0 ? "failed" : "ok"));
    }
    if (timed_out || abnormal || rc == 0) {
      if (abnormal_kind_out) *abnormal_kind_out = timed_out ? 1 : (crashed ? 2 : 0);
      const char *reason = timed_out ? "timed out on deliberately invalid source" :
                           abnormal ? "could not run normally on deliberately invalid source" :
                           "accepted deliberately invalid source";
      snprintf(err, err_cap, "--sanity-check-test-cmd: Layer 2 %s (%s)", reason, sample_file);
      return false;
    }
    tmt_run_after_failed_trial(cfg, "sanity-check-test-cmd", "failed");
  }
  return true;
}

bool tmt_c_run_test_cmd_on_mutant(const tmt_config *cfg,
                                  const tmt_mutant *m,
                                  const char *src_bytes, size_t src_len,
                                  const char *worker_dir,
                                  bool *test_failed, bool *timed_out,
                                  bool *grace_exited, bool *grace_escalated,
                                  bool *abnormal_signal,
                                  char *detail, size_t detail_cap) {
  *test_failed = false;
  *timed_out = false;
  if (grace_exited) *grace_exited = false;
  if (grace_escalated) *grace_escalated = false;
  if (abnormal_signal) *abnormal_signal = false;
#ifndef _WIN32
  if (g_tmt_interrupted != 0) return false;
#endif
  if (!cfg->test_cmd[0]) return false;

  double setup_t0 = tmt_now_ms();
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

  uint32_t l2_to = cfg->timeout_explicit ? cfg->timeout_sec : (cfg->timeout_sec * 2);
  char path[TMT_MAX_PATH], rel[TMT_MAX_PATH], workspace[TMT_MAX_PATH] = "";
  tmt_mkdir_p(worker_dir);
  bool ok = prepare_test_source(cfg, m->file, mutated, new_len, worker_dir,
                                "mutant.fst", rel, path, workspace);
  free(mutated);
  if (!ok) {
    if (workspace[0]) tmt_rm_rf(workspace);
    return false;
  }
  double exec_t0 = tmt_now_ms();
  int rc = tmt_run_shell_mutant(cfg->test_cmd, workspace[0] ? workspace : cfg->work_root,
                                path, rel, l2_to, cfg->kill_grace_sec,
                                timed_out, grace_escalated, NULL, 0);
  double exec_t1 = tmt_now_ms();
  if (workspace[0]) tmt_rm_rf(workspace);
#ifndef _WIN32
  if (g_tmt_interrupted != 0) return false;
  if (*timed_out && grace_exited) *grace_exited = !(grace_escalated && *grace_escalated);
#endif
  if (*timed_out && detail && detail_cap > 0) {
    snprintf(detail, detail_cap,
             "Layer 2 --test-cmd timed out after %us (setup %.1fs, exec %.1fs%s)",
             l2_to, (exec_t0 - setup_t0) / 1000.0, (exec_t1 - exec_t0) / 1000.0,
             (grace_escalated && *grace_escalated) ? ", SIGKILL after --kill-grace" : "");
  }
  if (!*timed_out && tmt_shell_rc_is_signal_or_crash(rc) && abnormal_signal) *abnormal_signal = true;
  /* cmd.exe reports a missing command as 9009. */
  if (!*timed_out && (rc == -1 || rc == 126 || rc == 127 || rc == 9009)) {
    snprintf(detail, detail_cap, "Layer 2 --test-cmd failed to launch (status %d)", rc);
    return false;
  }
#ifndef _WIN32
  /* The shell may relay a child's SIGKILL as 137. Assertion aborts still kill mutants. */
  if (!*timed_out && (rc == -(1000 + SIGKILL) || rc == 128 + SIGKILL)) {
    snprintf(detail, detail_cap, "Layer 2 --test-cmd terminated by SIGKILL");
    return false;
  }
#endif
  *test_failed = (!*timed_out && rc != 0);
  return true;
}

size_t tmt_c_run_trace_baseline(const tmt_config *cfg,
                                const char *scratch_dir,
                                tmt_trace_entry *entries, size_t max_entries,
                                bool *failed_out, char *warn_buf, size_t warn_cap) {
  if (failed_out) *failed_out = false;
  if (warn_buf && warn_cap > 0) warn_buf[0] = '\0';
  if (!cfg->c_file[0] || !cfg->c_test_cmd[0]) return 0;

  size_t c_len = 0;
  char *c_src = tmt_read_file(cfg->c_file, &c_len);
  if (!c_src || c_len == 0 || c_len > 16777216) {
    free(c_src);
    if (failed_out) *failed_out = true;
    if (warn_buf && warn_cap > 0) {
      snprintf(warn_buf, warn_cap, "failed to read --c-file '%s'", cfg->c_file);
    }
    return 0;
  }

  /* Run verified Pulse C comparison scanner to validate C file structure */
  const uint32_t cap = 4096;
  TmtPulseTypes_span *spans = (TmtPulseTypes_span *)calloc(cap, sizeof(TmtPulseTypes_span));
  uint8_t *ops = (uint8_t *)calloc(cap, sizeof(uint8_t));
  if (!spans || !ops) {
    free(c_src); free(spans); free(ops);
    if (failed_out) *failed_out = true;
    if (warn_buf && warn_cap > 0) {
      snprintf(warn_buf, warn_cap, "out of memory scanning --c-file '%s'", cfg->c_file);
    }
    return 0;
  }
  uint32_t found = TmtPulseCProbe_scan_c_comparisons((uint8_t *)c_src, (uint32_t)c_len,
                                                     spans, ops, cap);
  (void)found;
  free(spans);
  free(ops);
  free(c_src);

  char trace_path[TMT_MAX_PATH];
  snprintf(trace_path, sizeof(trace_path), "%s/c_trace.tsv", scratch_dir);
  bool timed_out = false;
  char cmd_err[512] = "";
  uint32_t base_to = cfg->baseline_timeout_sec > 0 ? cfg->baseline_timeout_sec : (cfg->timeout_sec * 2);
  int rc = tmt_run_shell_timeout_capture(cfg->c_test_cmd, cfg->work_root,
                                         "TMT_TRACE_OUT", trace_path,
                                         base_to, cfg->kill_grace_sec,
                                         &timed_out, cmd_err, sizeof(cmd_err));
  bool cmd_abnormal = (timed_out || rc != 0);
  if (cmd_abnormal) {
    if (timed_out) {
      tmt_run_after_abnormal_exit(cfg, "baseline-c-trace", "timeout");
    } else if (tmt_shell_rc_is_signal_or_crash(rc)) {
      tmt_run_after_abnormal_exit(cfg, "baseline-c-trace", "signal");
    }
    if (failed_out) *failed_out = true;
  }

  size_t count = 0;
  bool trace_incomplete = cmd_abnormal;
  FILE *fp = fopen(trace_path, "r");
  bool opened_trace = (fp != NULL);
  if (fp) {
    char line[1536];
    while (fgets(line, sizeof(line), fp)) {
      /* Discard truncated trailing lines without newline (e.g. interrupted write). */
      if (strchr(line, '\n') == NULL) {
        trace_incomplete = true;
        continue;
      }
      if (strcmp(line, "\n") == 0 || strcmp(line, "\r\n") == 0) {
        continue;
      }
      if (strcmp(line, "#PARTIAL\n") == 0 || strcmp(line, "#PARTIAL\r\n") == 0) {
        trace_incomplete = true;
        continue;
      }
      if (count >= max_entries) {
        trace_incomplete = true;
        break;
      }
      unsigned site = 0, fst_line = 0, op = 0;
      unsigned long long evals = 0;
      int hb = 0, he = 0, ha = 0, rc_flag = 0;
      long long mb = 0, ma = 0, rv = 0;
      char fst_file[TMT_MAX_PATH] = "";
      int consumed = 0;
      if (sscanf(line, "%u\t%1023[^\t]\t%u\t%llu\t%u\t%d\t%lld\t%d\t%d\t%lld\t%d\t%lld%n",
                 &site, fst_file, &fst_line, &evals, &op, &hb, &mb, &he, &ha, &ma, &rc_flag, &rv,
                 &consumed) == 12 &&
          consumed > 0 &&
          (line[consumed] == '\n' || (line[consumed] == '\r' && line[consumed + 1] == '\n'))) {
        tmt_trace_entry *e = &entries[count++];
        e->site_index = site;
        snprintf(e->fst_file, sizeof(e->fst_file), "%s", fst_file);
        e->fst_line = fst_line;
        e->eval_count = (uint64_t)evals;
        e->op = (uint8_t)op;
        e->has_below = hb != 0;
        e->max_below = (int64_t)mb;
        e->has_eq = he != 0;
        e->has_above = ha != 0;
        e->min_above = (int64_t)ma;
        e->rhs_const = rc_flag != 0;
        e->rhs_val = (int64_t)rv;
        e->partial = false;
      } else {
        trace_incomplete = true;
      }
    }
    if (ferror(fp)) trace_incomplete = true;
    fclose(fp);
  }
  if (trace_incomplete) {
    for (size_t i = 0; i < count; i++) entries[i].partial = true;
  }

  if (cmd_abnormal) {
    if (warn_buf && warn_cap > 0) {
      size_t el = strlen(cmd_err);
      while (el > 0 && (cmd_err[el - 1] == '\n' || cmd_err[el - 1] == '\r')) cmd_err[--el] = '\0';
      tmt_utf8_truncate_inplace(cmd_err, 200);
      char suffix[96];
      if (count > 0) {
        snprintf(suffix, sizeof(suffix), "(recovered %zu trace site(s) from partial trace)", count);
      } else {
        snprintf(suffix, sizeof(suffix), "(continuing without C operand trace)");
      }
      if (timed_out) {
        snprintf(warn_buf, warn_cap,
                 "--c-test-cmd timed out after %us (increase with --baseline-timeout SEC; %s)",
                 base_to, count > 0 ? "recovered partial C operand trace" : "continuing without C operand trace");
      } else if (cmd_err[0]) {
        snprintf(warn_buf, warn_cap, "--c-test-cmd failed (exit %d): %s %s",
                 rc, cmd_err, suffix);
      } else {
        snprintf(warn_buf, warn_cap, "--c-test-cmd failed (exit %d) %s", rc, suffix);
      }
      tmt_utf8_truncate_inplace(warn_buf, warn_cap - 1);
    }
    return count;
  }

  if (!opened_trace) {
    if (failed_out) *failed_out = true;
    if (warn_buf && warn_cap > 0) {
      snprintf(warn_buf, warn_cap, "--c-test-cmd exited 0 but did not produce trace file $TMT_TRACE_OUT (continuing without C operand trace)");
    }
    return 0;
  }
  if (count == 0) {
    if (failed_out) *failed_out = true;
    if (warn_buf && warn_cap > 0) {
      snprintf(warn_buf, warn_cap, "--c-test-cmd exited 0 but trace file $TMT_TRACE_OUT had 0 valid probe entries (continuing without C operand trace)");
    }
  } else if (trace_incomplete) {
    if (failed_out) *failed_out = true;
    if (warn_buf && warn_cap > 0) {
      snprintf(warn_buf, warn_cap,
               "--c-test-cmd produced an incomplete trace (recovered %zu partial trace site(s); checkpoint save suppressed)",
               count);
    }
  }
  return count;
}

static bool paths_match_file(const char *a, const char *b) {
  if (!a || !b || !a[0] || !b[0]) return false;
  if (strcmp(a, b) == 0) return true;
  size_t la = strlen(a), lb = strlen(b);
  if (la > lb && a[la - lb - 1] == '/' && strcmp(a + la - lb, b) == 0) return true;
  if (lb > la && b[lb - la - 1] == '/' && strcmp(b + lb - la, a) == 0) return true;
  return false;
}

static bool parse_decimal_prefix(const char *s, int64_t *out) {
  if (!s || !isdigit((unsigned char)s[0])) return false;
  uint64_t v = 0;
  for (size_t i = 0; s[i] && (isdigit((unsigned char)s[i]) || s[i] == '_'); i++) {
    if (s[i] == '_') continue;
    if (v > (uint64_t)INT64_MAX / 10) return false;
    v = v * 10 + (uint64_t)(s[i] - '0');
  }
  *out = (int64_t)v;
  return true;
}

void tmt_c_enrich_with_trace(tmt_trial_result *res,
                             const tmt_trace_entry *entries, size_t entry_count) {
  if (!res || entry_count == 0) return;
  uint32_t rule = res->mutant.cand.rule_id;
  if (rule != 1 && rule != 2 && rule != 7) return;

  int64_t orig_lit_val = 0;
  bool have_lit_val = (rule == 7) && parse_decimal_prefix(res->mutant.original_text, &orig_lit_val);
  if (rule == 7 && !have_lit_val) return;

  /* Require UNIQUE unambiguous attribution on (file, line, op / literal value)! */
  const tmt_trace_entry *matched = NULL;
  size_t match_count = 0;
  for (size_t i = 0; i < entry_count; i++) {
    const tmt_trace_entry *e = &entries[i];
    if (e->fst_line != res->mutant.cand.edit.line) continue;
    if (!paths_match_file(res->mutant.file, e->fst_file) &&
        !paths_match_file(res->mutant.canonical_file, e->fst_file)) continue;
    if ((rule == 1 || rule == 2) && e->op != (uint8_t)res->mutant.cand.orig_kind) continue;
    if (rule == 7 && (!e->rhs_const || e->rhs_val != orig_lit_val)) continue;
    matched = e;
    match_count++;
  }
  if (match_count != 1 || !matched) return;

  /* For partial/incomplete traces (abnormally terminated --c-test-cmd or dropped/truncated lines),
     sibling sites on the same line may be missing and later tests may not have run. Record confirmed
     reachability (eval_count > 0) without concluding UNREACHED, INPUT GAP, or ASSERTION GAP. */
  if (matched->partial) {
    if (matched->eval_count > 0) {
      res->has_trace = true;
      res->reached = true;
    }
    return;
  }

  res->has_trace = true;
  res->reached = (matched->eval_count > 0);
  if (!res->reached) return;

  if (matched->op >= 1 && matched->op <= 4 && matched->rhs_const) {
    TmtPulseInterval_observation obs = {
      .has_below = matched->has_below,
      .max_below = matched->max_below,
      .has_eq = matched->has_eq,
      .has_above = matched->has_above,
      .min_above = matched->min_above
    };
    TmtPulseInterval_threshold_plan plan =
      TmtPulseInterval_synthesize_thresholds((uint32_t)matched->op, matched->rhs_val, obs);

    if (rule == 1 || rule == 2) {
      res->diverged = plan.boundary_flip_diverges;
      if (!res->diverged) {
        res->has_witness = true;
        res->witness_val = matched->rhs_val;
        res->synthesized_threshold = matched->rhs_val;
      }
    } else if (rule == 7) {
      if (res->mutant.cand.repl_kind == 19 && plan.has_lower) {
        res->diverged = false;
        res->has_witness = true;
        res->witness_val = plan.lower_witness;
        res->synthesized_threshold = plan.lower_threshold;
      } else if (res->mutant.cand.repl_kind == 20 && plan.has_upper) {
        res->diverged = false;
        res->has_witness = true;
        res->witness_val = plan.upper_witness;
        res->synthesized_threshold = plan.upper_threshold;
      } else {
        res->diverged = true;
      }
    }
  }
}
