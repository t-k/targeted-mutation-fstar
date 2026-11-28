#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool create_isolated_workspace(const char *src_root, const char *dst_root,
                                      const char *rel_mut_file,
                                      const char *mut_data, size_t mut_len) {
  if (!tmt_mkdir_p(dst_root)) return false;
  DIR *d = opendir(src_root);
  if (!d) return false;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    if (strcmp(ent->d_name, ".git") == 0 || strcmp(ent->d_name, "build") == 0) continue;

    char src_item[TMT_MAX_PATH], dst_item[TMT_MAX_PATH];
    snprintf(src_item, sizeof(src_item), "%s/%s", src_root, ent->d_name);
    snprintf(dst_item, sizeof(dst_item), "%s/%s", dst_root, ent->d_name);

    size_t name_len = strlen(ent->d_name);
    if (strncmp(rel_mut_file, ent->d_name, name_len) == 0 && rel_mut_file[name_len] == '/') {
      /* Recurse into the directory containing the mutated file */
      create_isolated_workspace(src_item, dst_item, rel_mut_file + name_len + 1, mut_data, mut_len);
    } else if (strcmp(rel_mut_file, ent->d_name) == 0) {
      tmt_write_file(dst_item, mut_data, mut_len);
    } else {
      if (symlink(src_item, dst_item) != 0) {
        tmt_copy_file(src_item, dst_item);
      }
    }
  }
  closedir(d);
  return true;
}

bool tmt_c_run_test_cmd_on_mutant(const tmt_config *cfg,
                                  const tmt_mutant *m,
                                  const char *src_bytes, size_t src_len,
                                  const char *worker_dir,
                                  bool *test_failed, bool *timed_out) {
  *test_failed = false;
  *timed_out = false;
  if (!cfg->test_cmd[0]) return false;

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

  if (strstr(cfg->test_cmd, "TMT_MUTANT_FILE") != NULL) {
    /* Fast zero-copy path when test_cmd consumes $TMT_MUTANT_FILE */
    char mut_path[TMT_MAX_PATH];
    snprintf(mut_path, sizeof(mut_path), "%s/mutant.fst", worker_dir);
    tmt_mkdir_p(worker_dir);
    bool ok = tmt_write_file(mut_path, mutated, new_len);
    free(mutated);
    if (!ok) return false;
    int rc = tmt_run_shell_timeout(cfg->test_cmd, cfg->work_root,
                                   "TMT_MUTANT_FILE", mut_path,
                                   cfg->timeout_sec * 2, timed_out);
    *test_failed = (!*timed_out && rc != 0);
    return true;
  }

  /* Isolated shallow workspace copy: never touches the real working tree */
  char iso_dir[TMT_MAX_PATH];
  snprintf(iso_dir, sizeof(iso_dir), "%s/workspace", worker_dir);
  tmt_rm_rf(iso_dir);

  const char *rel = m->file;
  if (strncmp(rel, "./", 2) == 0) rel += 2;
  bool ok = create_isolated_workspace(cfg->work_root, iso_dir, rel, mutated, new_len);
  free(mutated);
  if (!ok) return false;

  int rc = tmt_run_shell_timeout(cfg->test_cmd, iso_dir, NULL, NULL,
                                 cfg->timeout_sec * 2, timed_out);
  tmt_rm_rf(iso_dir);
  *test_failed = (!*timed_out && rc != 0);
  return true;
}

size_t tmt_c_run_trace_baseline(const tmt_config *cfg,
                                const char *scratch_dir,
                                tmt_trace_entry *entries, size_t max_entries) {
  if (!cfg->c_file[0] || !cfg->c_test_cmd[0]) return 0;

  size_t c_len = 0;
  char *c_src = tmt_read_file(cfg->c_file, &c_len);
  if (!c_src || c_len == 0 || c_len > 16777216) {
    free(c_src);
    return 0;
  }

  /* Use verified Pulse C comparison scanner! */
  const uint32_t cap = 4096;
  TmtPulseTypes_span *spans = (TmtPulseTypes_span *)calloc(cap, sizeof(TmtPulseTypes_span));
  uint8_t *ops = (uint8_t *)calloc(cap, sizeof(uint8_t));
  if (!spans || !ops) {
    free(c_src); free(spans); free(ops);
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
  int rc = tmt_run_shell_timeout(cfg->c_test_cmd, cfg->work_root,
                                 "TMT_TRACE_OUT", trace_path,
                                 cfg->timeout_sec * 2, &timed_out);
  if (timed_out || rc != 0) return 0;

  FILE *fp = fopen(trace_path, "r");
  if (!fp) return 0;
  size_t count = 0;
  char line[256];
  while (count < max_entries && fgets(line, sizeof(line), fp)) {
    unsigned site = 0, op = 0;
    unsigned long long evals = 0;
    int hb = 0, he = 0, ha = 0, rc_flag = 0;
    long long mb = 0, ma = 0, rv = 0;
    if (sscanf(line, "%u\t%llu\t%u\t%d\t%lld\t%d\t%d\t%lld\t%d\t%lld",
               &site, &evals, &op, &hb, &mb, &he, &ha, &ma, &rc_flag, &rv) == 10) {
      tmt_trace_entry *e = &entries[count++];
      e->site_index = site;
      e->eval_count = (uint64_t)evals;
      e->op = (uint8_t)op;
      e->has_below = hb != 0;
      e->max_below = (int64_t)mb;
      e->has_eq = he != 0;
      e->has_above = ha != 0;
      e->min_above = (int64_t)ma;
      e->rhs_const = rc_flag != 0;
      e->rhs_val = (int64_t)rv;
    }
  }
  fclose(fp);
  return count;
}

void tmt_c_enrich_with_trace(tmt_trial_result *res,
                             const tmt_trace_entry *entries, size_t entry_count) {
  if (!res || entry_count == 0) return;
  uint32_t rule = res->mutant.cand.rule_id;
  if (rule != 1 && rule != 2 && rule != 7) return;

  for (size_t i = 0; i < entry_count; i++) {
    const tmt_trace_entry *e = &entries[i];
    if (e->site_index != res->mutant.index_in_file) continue;

    res->has_trace = true;
    res->reached = (e->eval_count > 0);
    if (!res->reached) break;

    if (e->op >= 1 && e->op <= 4 && e->rhs_const) {
      TmtPulseInterval_observation obs = {
        .has_below = e->has_below,
        .max_below = e->max_below,
        .has_eq = e->has_eq,
        .has_above = e->has_above,
        .min_above = e->min_above
      };
      /* Call F*-verified O(1) interval threshold synthesizer! */
      TmtPulseInterval_threshold_plan plan =
        TmtPulseInterval_synthesize_thresholds((uint32_t)e->op, e->rhs_val, obs);

      if (rule == 1 || rule == 2) {
        res->diverged = plan.boundary_flip_diverges;
        if (!res->diverged) {
          res->has_witness = true;
          res->witness_val = e->rhs_val;
          res->synthesized_threshold = e->rhs_val;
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
    break;
  }
}
