#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
  char path[TMT_MAX_PATH];
  char *bytes;
  size_t len;
} loaded_file;

static const tmt_trial_result *find_checkpoint_result(const tmt_result_list *cp, const char *id) {
  for (size_t i = 0; i < cp->count; i++) {
    if (strcmp(cp->items[i].mutant.finding_id, id) == 0) return &cp->items[i];
  }
  return NULL;
}

static bool is_in_baseline(char ids[][128], size_t count, const char *id) {
  for (size_t i = 0; i < count; i++) {
    if (strcmp(ids[i], id) == 0) return true;
  }
  return false;
}

static void run_single_trial(const tmt_config *cfg,
                             const tmt_mutant *m,
                             const char *src_bytes, size_t src_len,
                             const char *baseline_cache,
                             const char *worker_dir,
                             const tmt_trace_entry *trace_entries, size_t trace_count,
                             tmt_trial_result *out) {
  memset(out, 0, sizeof(*out));
  out->mutant = *m;
  double t0 = tmt_now_ms();

  if (m->cand.ignored) {
    out->verdict = TmtPulseTypes_classify_verdict(true, false, false, false, false, false, false, false, false);
    out->duration_ms = tmt_now_ms() - t0;
    return;
  }

  bool proof_passed = false, timed_out = false;
  if (!tmt_fstar_check_mutant(cfg, m, src_bytes, src_len, baseline_cache, worker_dir,
                              &proof_passed, &timed_out, out->detail, sizeof(out->detail))) {
    out->infra_error = true;
    out->verdict = 7;
    out->duration_ms = tmt_now_ms() - t0;
    return;
  }
  out->proof_passed = proof_passed;

  if (!timed_out && proof_passed && !cfg->proof_only && cfg->test_cmd[0]) {
    bool test_failed = false, test_to = false;
    if (!tmt_c_run_test_cmd_on_mutant(cfg, m, src_bytes, src_len, worker_dir,
                                      &test_failed, &test_to)) {
      out->infra_error = true;
      snprintf(out->detail, sizeof(out->detail), "failed to prepare isolated Layer 2 workspace");
      out->verdict = 7;
      out->duration_ms = tmt_now_ms() - t0;
      return;
    }
    out->test_ran = true;
    out->test_failed = test_failed;
    if (test_to) timed_out = true;
  }

  if (!timed_out && proof_passed && trace_count > 0) {
    tmt_c_enrich_with_trace(out, trace_entries, trace_count);
  }

  /* Verified F* verdict classification! */
  out->verdict = TmtPulseTypes_classify_verdict(
    false, timed_out, out->proof_passed,
    out->test_ran, out->test_failed,
    out->has_trace, out->reached, out->diverged, out->has_witness);
  out->duration_ms = tmt_now_ms() - t0;
}

int main(int argc, char **argv) {
  tmt_config cfg;
  tmt_config_init(&cfg);
  if (tmt_file_exists("targeted-mutation-fstar.json")) {
    tmt_config_load_project_file(&cfg, "targeted-mutation-fstar.json");
  } else if (tmt_file_exists("targeted-mutation-pulse.json")) {
    tmt_config_load_project_file(&cfg, "targeted-mutation-pulse.json");
  }

  char err[512] = "";
  if (!tmt_config_parse_args(&cfg, argc, argv, err, sizeof(err))) {
    fprintf(stderr, "error: %s\n", err);
    return 1;
  }
  if (cfg.cmd_help) {
    tmt_print_help(stdout);
    return 0;
  }
  if (cfg.cmd_list_rules) {
    tmt_print_rules(stdout);
    return 0;
  }
  if (cfg.cmd_version) {
    printf("targeted-mutation-fstar %s\n", TMT_VERSION);
    return 0;
  }
  tmt_config_autodiscover(&cfg);

  if (cfg.since_rev[0]) {
    if (!tmt_load_git_diff_lines(&cfg, cfg.since_rev, err, sizeof(err))) {
      fprintf(stderr, "error: %s\n", err);
      return 1;
    }
  }

  char files[TMT_MAX_FILES][TMT_MAX_PATH];
  uint32_t file_count = 0;
  if (cfg.target_count == 0) {
    tmt_collect_fst_files(".", files, &file_count, TMT_MAX_FILES);
  } else {
    for (uint32_t i = 0; i < cfg.target_count; i++) {
      if (!tmt_collect_fst_files(cfg.targets[i], files, &file_count, TMT_MAX_FILES)) {
        fprintf(stderr, "error: cannot access target '%s'\n", cfg.targets[i]);
        return 1;
      }
    }
  }
  if (file_count == 0) {
    fprintf(stderr, "error: no .fst files found\n");
    return 1;
  }

  /* Load files and run verified Pulse extractor with dynamic capacity (zero silent truncation!) */
  loaded_file *loaded = (loaded_file *)calloc(file_count, sizeof(loaded_file));
  tmt_mutant *mutants = NULL;
  size_t mutant_count = 0, mutant_cap = 0;
  uint32_t *mutant_file_idx = NULL;

  uint32_t cand_cap = 4096;
  TmtPulseTypes_candidate *cand_buf = (TmtPulseTypes_candidate *)calloc(cand_cap, sizeof(*cand_buf));

  for (uint32_t fi = 0; fi < file_count; fi++) {
    snprintf(loaded[fi].path, sizeof(loaded[fi].path), "%s", files[fi]);
    loaded[fi].bytes = tmt_read_file(files[fi], &loaded[fi].len);
    if (!loaded[fi].bytes) {
      fprintf(stderr, "error: failed to read '%s'\n", files[fi]);
      return 1;
    }
    if (loaded[fi].len > 16777216) {
      fprintf(stderr, "error: file '%s' exceeds 16 MiB limit\n", files[fi]);
      return 1;
    }

    uint32_t n = 0;
    for (;;) {
      n = TmtPulseExtractor_extract_fst(
        (uint8_t *)loaded[fi].bytes, (uint32_t)loaded[fi].len,
        cand_buf, cand_cap, cfg.include_specs, cfg.full_mutators);
      if (n < cand_cap) break;
      if (cand_cap >= 1048576) {
        fprintf(stderr, "error: candidate limit exceeded on '%s' (>%u candidates)\n", files[fi], cand_cap);
        return 1;
      }
      cand_cap *= 2;
      TmtPulseTypes_candidate *nbuf = (TmtPulseTypes_candidate *)calloc(cand_cap, sizeof(*nbuf));
      if (!nbuf) {
        fprintf(stderr, "error: out of memory growing candidate buffer\n");
        return 1;
      }
      free(cand_buf);
      cand_buf = nbuf;
    }

    char canonical[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg.work_root, files[fi], canonical, sizeof(canonical));
    char mod_name[128];
    tmt_extract_module_name(loaded[fi].bytes, loaded[fi].len, mod_name, sizeof(mod_name));

    /* Build O(L) SIMD line-offset + top-level-fn index ONCE per file (eliminates O(N*L) scan!) */
    tmt_file_index fidx;
    if (!tmt_file_index_build(&fidx, loaded[fi].bytes, loaded[fi].len)) {
      fprintf(stderr, "error: out of memory indexing '%s'\n", files[fi]);
      return 1;
    }

    for (uint32_t ci = 0; ci < n; ci++) {
      const TmtPulseTypes_candidate *c = &cand_buf[ci];
      if (!tmt_rule_selected(&cfg, c->rule_id)) continue;
      if (!tmt_line_selected(&cfg, files[fi], c->edit.line) &&
          !tmt_line_selected(&cfg, canonical, c->edit.line)) continue;

      char fn_name[128];
      tmt_file_index_enclosing_fn(&fidx, c->edit.first, fn_name, sizeof(fn_name));
      if (!tmt_fn_selected(&cfg, fn_name)) continue;

      char orig[64], repl[64];
      if (!tmt_compute_replacement(c, loaded[fi].bytes, loaded[fi].len,
                                   orig, sizeof(orig), repl, sizeof(repl))) {
        continue;
      }

      if (mutant_count >= mutant_cap) {
        size_t ncap = mutant_cap ? mutant_cap * 2 : 128;
        mutants = (tmt_mutant *)realloc(mutants, ncap * sizeof(*mutants));
        mutant_file_idx = (uint32_t *)realloc(mutant_file_idx, ncap * sizeof(*mutant_file_idx));
        mutant_cap = ncap;
      }
      tmt_mutant *m = &mutants[mutant_count];
      memset(m, 0, sizeof(*m));
      snprintf(m->file, sizeof(m->file), "%s", files[fi]);
      snprintf(m->canonical_file, sizeof(m->canonical_file), "%s", canonical);
      snprintf(m->module_name, sizeof(m->module_name), "%s", mod_name);
      snprintf(m->enclosing_fn, sizeof(m->enclosing_fn), "%s", fn_name);
      tmt_file_index_source_line(&fidx, c->edit.line, m->source_line, sizeof(m->source_line));
      m->index_in_file = ci;
      m->cand = *c;
      snprintf(m->original_text, sizeof(m->original_text), "%s", orig);
      snprintf(m->replacement_text, sizeof(m->replacement_text), "%s", repl);
      tmt_make_finding_id(canonical, c, orig, repl, m->finding_id, sizeof(m->finding_id));
      mutant_file_idx[mutant_count] = fi;
      mutant_count++;
    }
    tmt_file_index_free(&fidx);
  }
  free(cand_buf);

  /* Apply sharding */
  if (cfg.shard_total > 0) {
    size_t kept = 0;
    for (size_t i = 0; i < mutant_count; i++) {
      if ((int32_t)(i % (size_t)cfg.shard_total) == cfg.shard_index) {
        mutants[kept] = mutants[i];
        mutant_file_idx[kept] = mutant_file_idx[i];
        kept++;
      }
    }
    mutant_count = kept;
  }

  /* --list mode: output extracted candidates without running F* */
  if (cfg.cmd_list) {
    if (cfg.format == TMT_FMT_JSON) {
      printf("{\"schemaVersion\":%d,\"count\":%zu,\"candidates\":[\n", TMT_SCHEMA_VERSION, mutant_count);
      for (size_t i = 0; i < mutant_count; i++) {
        printf("  {\"id\":\"%s\",\"file\":\"%s\",\"line\":%u,\"column\":%u,\"rule\":\"%s\",\"original\":\"%s\",\"replacement\":\"%s\",\"ignored\":%s}%s\n",
               mutants[i].finding_id, mutants[i].file,
               mutants[i].cand.edit.line, mutants[i].cand.edit.col,
               tmt_rule_name(mutants[i].cand.rule_id),
               mutants[i].original_text, mutants[i].replacement_text,
               mutants[i].cand.ignored ? "true" : "false",
               i + 1 < mutant_count ? "," : "");
      }
      printf("]}\n");
    } else {
      for (size_t i = 0; i < mutant_count; i++) {
        printf("%s:%u:%u  %s  `%s` -> `%s`%s\n",
               mutants[i].file, mutants[i].cand.edit.line, mutants[i].cand.edit.col,
               tmt_rule_name(mutants[i].cand.rule_id),
               mutants[i].original_text, mutants[i].replacement_text,
               mutants[i].cand.ignored ? "  [ignored]" : "");
      }
      printf("Total: %zu candidates across %u files\n", mutant_count, file_count);
    }
    for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
    free(loaded); free(mutants); free(mutant_file_idx);
    return 0;
  }

  /* Compute checkpoint context fingerprint & load checkpoint BEFORE baseline build */
  uint64_t ch = tmt_fnv1a64_init();
  for (uint32_t fi = 0; fi < file_count; fi++) {
    char cpath[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg.work_root, loaded[fi].path, cpath, sizeof(cpath));
    ch = tmt_fnv1a64_update(ch, cpath, strlen(cpath));
    ch = tmt_fnv1a64_update(ch, loaded[fi].bytes, loaded[fi].len);
  }
  ch = tmt_fnv1a64_update(ch, cfg.fstar_args, strlen(cfg.fstar_args));
  ch = tmt_fnv1a64_update(ch, cfg.test_cmd, strlen(cfg.test_cmd));
  ch = tmt_fnv1a64_update(ch, cfg.c_file, strlen(cfg.c_file));
  ch = tmt_fnv1a64_update(ch, cfg.c_test_cmd, strlen(cfg.c_test_cmd));
  char cfg_bits[64];
  int cbl = snprintf(cfg_bits, sizeof(cfg_bits), "%u:%d:%d",
                     cfg.z3rlimit, cfg.proof_only ? 1 : 0, cfg.fast_fn ? 1 : 0);
  if (cbl > 0) ch = tmt_fnv1a64_update(ch, cfg_bits, (size_t)cbl);
  char ctx_hex[32];
  snprintf(ctx_hex, sizeof(ctx_hex), "%016llx", (unsigned long long)ch);

  tmt_result_list checkpoint_done = {0};
  if (cfg.checkpoint_path[0] && tmt_file_exists(cfg.checkpoint_path)) {
    tmt_checkpoint_load(cfg.checkpoint_path, ctx_hex, &checkpoint_done);
  }

  size_t remaining_trials = 0;
  for (size_t i = 0; i < mutant_count; i++) {
    if (!mutants[i].cand.ignored &&
        !find_checkpoint_result(&checkpoint_done, mutants[i].finding_id)) {
      remaining_trials++;
    }
  }

  /* Create isolated scratch workspace for baseline cache & workers */
  char scratch_tpl[] = "/tmp/tmt-pulse-XXXXXX";
  char *scratch_dir = mkdtemp(scratch_tpl);
  if (!scratch_dir) {
    fprintf(stderr, "error: failed to create temporary scratch directory\n");
    return 1;
  }

  char baseline_cache[TMT_MAX_PATH] = "";
  if (remaining_trials > 0) {
    /* Pre-flight check that fstar.exe actually exists before baseline build */
    if (!tmt_check_executable_available(cfg.fstar_exe, err, sizeof(err))) {
      fprintf(stderr, "error: %s\n", err);
      tmt_rm_rf(scratch_dir);
      return 1;
    }

    if (cfg.cache_dir[0]) {
      snprintf(baseline_cache, sizeof(baseline_cache), "%s", cfg.cache_dir);
    } else {
      snprintf(baseline_cache, sizeof(baseline_cache), "%s/baseline-cache", scratch_dir);
      if (!cfg.quiet) fprintf(stderr, "Building baseline F* cache for %u file(s)...\n", file_count);
      double max_base_sec = 0.0;
      if (!tmt_fstar_build_baseline_cache(&cfg, files, file_count, baseline_cache,
                                          &max_base_sec, err, sizeof(err))) {
        fprintf(stderr, "error: %s\n", err);
        tmt_rm_rf(scratch_dir);
        return 1;
      }
      uint32_t recommended = (uint32_t)(max_base_sec * 2.0 + 10.0);
      if (!cfg.timeout_explicit && recommended > cfg.timeout_sec) {
        if (!cfg.quiet) {
          fprintf(stderr, "Baseline took %.1fs; auto-scaling per-trial timeout to %us\n",
                  max_base_sec, recommended);
        }
        cfg.timeout_sec = recommended;
      } else if (cfg.timeout_explicit && max_base_sec > (double)cfg.timeout_sec && !cfg.quiet) {
        fprintf(stderr, "warning: baseline took %.1fs which exceeds --timeout %us\n",
                max_base_sec, cfg.timeout_sec);
      }
    }

    /* Pre-check --test-cmd on unmodified baseline so broken commands abort immediately */
    if (!cfg.proof_only && cfg.test_cmd[0]) {
      if (!tmt_c_check_baseline_test_cmd(&cfg, loaded[0].path, loaded[0].bytes, loaded[0].len,
                                         scratch_dir, err, sizeof(err))) {
        fprintf(stderr, "error: %s\n", err);
        tmt_rm_rf(scratch_dir);
        return 1;
      }
    }
  }

  /* Optional Layer 2 C baseline trace */
  tmt_trace_entry trace_entries[4096];
  size_t trace_count = 0;
  if (remaining_trials > 0 && !cfg.proof_only && cfg.c_file[0] && cfg.c_test_cmd[0]) {
    if (!cfg.quiet) fprintf(stderr, "Running Layer 2 C operand trace baseline...\n");
    trace_count = tmt_c_run_trace_baseline(&cfg, scratch_dir, trace_entries, 4096);
  }

  /* Load baseline if provided */
  char baseline_ids[4096][128];
  size_t baseline_count = 0;
  if (cfg.baseline_in[0]) {
    tmt_baseline_load(cfg.baseline_in, baseline_ids, &baseline_count, 4096);
  }

  tmt_result_list results = {0};
  results.items = (tmt_trial_result *)calloc(mutant_count ? mutant_count : 1, sizeof(tmt_trial_result));
  results.count = mutant_count;
  results.capacity = mutant_count;

  /* Parallel worker pool (fork + pipe, clean per-worker isolation) */
  uint32_t workers = cfg.concurrency > 0 ? cfg.concurrency : 1;
  if (workers > mutant_count && mutant_count > 0) workers = (uint32_t)mutant_count;
  bool any_infra_error = false;
  size_t evaluated_count = 0;

  if (!cfg.quiet) {
    fprintf(stderr, "Evaluating %zu mutant(s) with %u worker(s)...\n", mutant_count, workers);
  }

  if (workers <= 1) {
    char wdir[TMT_MAX_PATH];
    snprintf(wdir, sizeof(wdir), "%s/worker-0", scratch_dir);
    for (size_t i = 0; i < mutant_count; i++) {
      const tmt_trial_result *prev = find_checkpoint_result(&checkpoint_done, mutants[i].finding_id);
      if (prev) {
        results.items[i] = *prev;
        results.items[i].mutant = mutants[i];
      } else {
        uint32_t fi = mutant_file_idx[i];
        run_single_trial(&cfg, &mutants[i], loaded[fi].bytes, loaded[fi].len,
                         baseline_cache, wdir, trace_entries, trace_count, &results.items[i]);
        if (results.items[i].infra_error) {
          any_infra_error = true;
        } else if (cfg.checkpoint_path[0]) {
          tmt_checkpoint_append(cfg.checkpoint_path, ctx_hex, &results.items[i]);
        }
      }
      evaluated_count++;
      if (is_in_baseline(baseline_ids, baseline_count, mutants[i].finding_id)) {
        results.items[i].suppressed_by_baseline = true;
      }
      if (!cfg.quiet) {
        fprintf(stderr, "\r[%zu/%zu] %s", i + 1, mutant_count, tmt_verdict_name(results.items[i].verdict));
      }
    }
    if (!cfg.quiet && mutant_count > 0) fprintf(stderr, "\n");
  } else {
    typedef struct {
      pid_t pid;
      int pipe_fd;
      size_t mutant_idx;
      char wdir[TMT_MAX_PATH];
      bool active;
    } worker_slot;

    worker_slot *slots = (worker_slot *)calloc(workers, sizeof(worker_slot));
    size_t next_idx = 0, completed = 0;
    uint32_t active_workers = 0;

    while (completed < mutant_count) {
      /* Launch idle workers */
      for (uint32_t w = 0; w < workers && next_idx < mutant_count; w++) {
        if (slots[w].active) continue;
        size_t idx = next_idx;
        const tmt_trial_result *prev = find_checkpoint_result(&checkpoint_done, mutants[idx].finding_id);
        if (prev) {
          next_idx++;
          results.items[idx] = *prev;
          results.items[idx].mutant = mutants[idx];
          if (is_in_baseline(baseline_ids, baseline_count, mutants[idx].finding_id)) {
            results.items[idx].suppressed_by_baseline = true;
          }
          completed++;
          evaluated_count++;
          w--; /* reuse slot immediately */
          continue;
        }
        int pfd[2];
        if (pipe(pfd) != 0) {
          any_infra_error = true;
          break;
        }
        snprintf(slots[w].wdir, sizeof(slots[w].wdir), "%s/worker-%u", scratch_dir, w);
        pid_t pid = fork();
        if (pid < 0) {
          close(pfd[0]); close(pfd[1]);
          any_infra_error = true;
          break;
        }
        if (pid == 0) {
          close(pfd[0]);
          tmt_trial_result tr;
          uint32_t fi = mutant_file_idx[idx];
          run_single_trial(&cfg, &mutants[idx], loaded[fi].bytes, loaded[fi].len,
                           baseline_cache, slots[w].wdir, trace_entries, trace_count, &tr);
          ssize_t wr = write(pfd[1], &tr, sizeof(tr));
          (void)wr;
          close(pfd[1]);
          _exit(0);
        }
        next_idx++;
        close(pfd[1]);
        slots[w].pid = pid;
        slots[w].pipe_fd = pfd[0];
        slots[w].mutant_idx = idx;
        slots[w].active = true;
        active_workers++;
      }

      if (active_workers == 0) break;

      /* Reap any finished worker */
      int status = 0;
      pid_t done_pid = waitpid(-1, &status, 0);
      if (done_pid <= 0) {
        any_infra_error = true;
        break;
      }
      for (uint32_t w = 0; w < workers; w++) {
        if (slots[w].active && slots[w].pid == done_pid) {
          tmt_trial_result tr;
          memset(&tr, 0, sizeof(tr));
          ssize_t rd = read(slots[w].pipe_fd, &tr, sizeof(tr));
          close(slots[w].pipe_fd);
          slots[w].active = false;
          active_workers--;
          size_t idx = slots[w].mutant_idx;
          if (rd == (ssize_t)sizeof(tr)) {
            results.items[idx] = tr;
            if (tr.infra_error) any_infra_error = true;
          } else {
            results.items[idx].mutant = mutants[idx];
            results.items[idx].verdict = 7;
            results.items[idx].infra_error = true;
            any_infra_error = true;
          }
          if (!results.items[idx].infra_error && cfg.checkpoint_path[0]) {
            tmt_checkpoint_append(cfg.checkpoint_path, ctx_hex, &results.items[idx]);
          }
          if (is_in_baseline(baseline_ids, baseline_count, mutants[idx].finding_id)) {
            results.items[idx].suppressed_by_baseline = true;
          }
          completed++;
          evaluated_count++;
          if (!cfg.quiet) {
            fprintf(stderr, "\r[%zu/%zu] %s", completed, mutant_count,
                    tmt_verdict_name(results.items[idx].verdict));
          }
          break;
        }
      }
    }
    if (!cfg.quiet && mutant_count > 0) fprintf(stderr, "\n");
    free(slots);
  }

  if (cfg.baseline_out[0]) {
    tmt_baseline_save(cfg.baseline_out, &results);
  }

  tmt_report_emit(&cfg, &results, stdout);

  int exit_code = 0;
  if (any_infra_error || evaluated_count != mutant_count) {
    fprintf(stderr, "error: %zu/%zu mutant(s) completed with infrastructure errors\n",
            evaluated_count, mutant_count);
    exit_code = 1;
  } else {
    for (size_t i = 0; i < results.count; i++) {
      if (results.items[i].suppressed_by_baseline) continue;
      uint8_t v = results.items[i].verdict;
      if (cfg.fail_on_spec_gaps && v == 2) exit_code = 2;
      if (cfg.fail_on_gaps && (v == 2 || v == 3 || v == 4 || v == 5)) exit_code = 2;
    }
  }

  tmt_rm_rf(scratch_dir);
  for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
  free(loaded);
  free(mutants);
  free(mutant_file_idx);
  free(results.items);
  free(checkpoint_done.items);
  return exit_code;
}
