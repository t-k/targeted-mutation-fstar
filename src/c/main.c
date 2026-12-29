#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
/* UCRT stat() follows symlinks and returns ENOENT for a broken symlink;
 * GetFileAttributesA() inspects the link entry itself without following it. */
#define TMT_PATH_ABSENT(p, st_var) \
  (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES && \
   (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) && \
   stat((p), &(st_var)) != 0 && errno == ENOENT)
#else
#include <signal.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/mman.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <time.h>
#include <unistd.h>
#define TMT_PATH_ABSENT(p, st_var) (lstat((p), &(st_var)) != 0 && errno == ENOENT)

/* Called only after waitpid has accounted for the worker. A command
   runs in a separate process group so that timeouts can spare the worker. */
static bool retire_command_group(_Atomic int *slot) {
  pid_t group = atomic_exchange(slot, 0);
  if (group <= 1) return true;
  if (kill(-group, SIGTERM) < 0 && errno != ESRCH) return false;
  double start = tmt_now_ms();
  bool escalated = false;
  for (;;) {
#ifdef __linux__
    /* As subreaper we own any orphaned grandchildren, including zombies. */
    while (waitpid(-group, NULL, WNOHANG) > 0) {}
#endif
    if (kill(-group, 0) < 0 && errno == ESRCH) return true;
    double elapsed = tmt_now_ms() - start;
    if (!escalated && elapsed >= 100) {
      if (kill(-group, SIGKILL) < 0 && errno != ESRCH) return false;
      escalated = true;
    }
    if (elapsed >= 3000) {
      fprintf(stderr, "error: command group %ld did not exit after SIGKILL\n", (long)group);
      return false;
    }
    struct timespec ts = {0, 2000000};
    nanosleep(&ts, NULL);
  }
}

static void handle_interrupt_signal(int sig) {
  g_tmt_interrupted = sig;
}

static void install_interrupt_handlers(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_interrupt_signal;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0; /* Do not set SA_RESTART so waitpid() returns EINTR immediately */
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
}
#endif

typedef struct {
  char path[TMT_MAX_PATH];
  char *bytes;
  size_t len;
} loaded_file;

static void list_hint_fields(const tmt_mutant *m) {
  fputs(",\"fileHash\":", stdout);
  tmt_json_escape(stdout, m->file_hash);
  if (m->equal_endpoints)
    fputs(",\"equivalenceHint\":\"" ENDPOINT_REASON "\"", stdout);
  if (m->pal_hint) {
    fputs(",\"palEquivalenceHint\":", stdout);
    tmt_json_escape(stdout, m->pal_hint);
  }
}

typedef struct {
  char key[TMT_MAX_PATH];
  char path[TMT_MAX_PATH];
  uint32_t input_index;
} target_file;

static int cmp_file_path(const void *a, const void *b) {
  const target_file *x = a, *y = b;
  int order = strcmp(x->key, y->key);
  return order ? order : strcmp(x->path, y->path);
}

static const tmt_trial_result *find_checkpoint_result(const tmt_result_index *cp, const char *id) {
  if (!cp->rows.count) return NULL;
  size_t bucket = tmt_fnv1a64(id, strlen(id)) % cp->rows.capacity;
  for (size_t n = cp->heads[bucket]; n; n = cp->rows.items[n - 1].next_match) {
    const tmt_trial_result *r = &cp->rows.items[n - 1];
    if (strcmp(r->mutant.finding_id, id) == 0) return r;
  }
  return NULL;
}

static const tmt_trial_result *find_prior_killed_result(const tmt_result_index *pk,
                                                        const char *id,
                                                        const char *file_hash) {
  if (!pk || !pk->rows.count || !id || !file_hash || !file_hash[0]) return NULL;
  uint64_t h = tmt_fnv1a64_update(tmt_fnv1a64(id, strlen(id)), file_hash, strlen(file_hash));
  for (size_t n = pk->heads[h % pk->rows.capacity]; n; n = pk->rows.items[n - 1].next_match) {
    const tmt_trial_result *r = &pk->rows.items[n - 1];
    if (strcmp(r->mutant.finding_id, id) == 0 && strcmp(r->mutant.file_hash, file_hash) == 0) return r;
  }
  return NULL;
}

typedef struct {
  size_t idx;
  uint64_t rank;
  const char *id;
} sample_prior_cand;

static int cmp_sample_prior_cand(const void *a, const void *b) {
  const sample_prior_cand *ca = (const sample_prior_cand *)a;
  const sample_prior_cand *cb = (const sample_prior_cand *)b;
  if (ca->rank < cb->rank) return -1;
  if (ca->rank > cb->rank) return 1;
  return strcmp(ca->id, cb->id);
}

static bool select_sampled_prior_killed(const tmt_mutant *mutants, size_t mutant_count,
                                        const tmt_result_index *prior_killed,
                                        uint32_t sample_limit,
                                        bool *sampled_out,
                                        size_t *count_out) {
  if (count_out) *count_out = 0;
  if (!sampled_out || mutant_count == 0) return true;
  memset(sampled_out, 0, mutant_count * sizeof(bool));
  if (sample_limit == 0 || !prior_killed || prior_killed->rows.count == 0) return true;

  sample_prior_cand *cands = (sample_prior_cand *)calloc(mutant_count, sizeof(*cands));
  if (!cands) return false;
  size_t eligible = 0;
  for (size_t i = 0; i < mutant_count; i++) {
    if (mutants[i].cand.ignored) continue;
    if (find_prior_killed_result(prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL) {
      uint64_t h = tmt_fnv1a64_init();
      h = tmt_fnv1a64_update(h, "sample-prior-killed:", 20);
      h = tmt_fnv1a64_update(h, mutants[i].finding_id, strlen(mutants[i].finding_id));
      cands[eligible].idx = i;
      cands[eligible].rank = h;
      cands[eligible].id = mutants[i].finding_id;
      eligible++;
    }
  }
  if (eligible == 0) {
    free(cands);
    return true;
  }
  qsort(cands, eligible, sizeof(*cands), cmp_sample_prior_cand);
  size_t pick = (size_t)sample_limit < eligible ? (size_t)sample_limit : eligible;
  for (size_t i = 0; i < pick; i++) {
    sampled_out[cands[i].idx] = true;
  }
  free(cands);
  if (count_out) *count_out = pick;
  return true;
}

static bool trial_result_is_conclusive_non_kill(const tmt_trial_result *r) {
  if (!r || r->unevaluated || r->infra_error) return false;
  if (r->verdict == 1 || r->verdict == 7 || r->verdict == 8) return false;
  if (r->verdict == 2) return !(r->test_ran && r->test_failed);
  return r->verdict == 3 || r->verdict == 4 || r->verdict == 5 || r->verdict == 6;
}

static void annotate_sampled_prior(const tmt_result_index *prior_killed,
                                   tmt_trial_result *res,
                                   size_t *disagreed_counter) {
  if (!res || res->unevaluated) return;
  res->sampled_prior_killed = true;
  const tmt_trial_result *orig_pk = find_prior_killed_result(
    prior_killed, res->mutant.finding_id, res->mutant.file_hash);
  if (orig_pk) {
    res->has_prior_killed = true;
    res->prior_verdict = orig_pk->verdict;
    res->prior_proof_passed = orig_pk->proof_passed;
    res->prior_test_ran = orig_pk->test_ran;
    res->prior_test_failed = orig_pk->test_failed;
    bool prior_was_l2_test_kill = (orig_pk->verdict == 2 && orig_pk->test_ran && orig_pk->test_failed);
    bool layer_not_executed = (prior_was_l2_test_kill && res->verdict == 2 && !res->test_ran);
    if (trial_result_is_conclusive_non_kill(res) && !layer_not_executed) {
      res->prior_disagreed = true;
      if (disagreed_counter) (*disagreed_counter)++;
    }
  }
}

static void emit_stderr_sanitized(const char *s) {
  if (!s) return;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    if (c == '\n' || c == '\r' || c == '\t') {
      fputc(' ', stderr);
    } else if (c < 0x20 || c == 0x7f) {
      fprintf(stderr, "\\x%02x", (unsigned)c);
    } else {
      fputc((int)c, stderr);
    }
  }
}

static void apply_baseline_guard(const tmt_baseline_entry *entries, size_t count,
                                 tmt_trial_result *res,
                                 size_t *mismatched_counter,
                                 bool quiet) {
  if (!entries || count == 0 || !res || res->unevaluated) return;
  char detail[256] = "";
  tmt_baseline_match_status st = tmt_baseline_match_mutant(entries, count, &res->mutant,
                                                           detail, sizeof(detail));
  if (st == TMT_BASELINE_MATCH) {
    res->suppressed_by_baseline = true;
  } else if (st == TMT_BASELINE_MISMATCH) {
    if (mismatched_counter) (*mismatched_counter)++;
    if (!quiet) {
      fputs("warning: baseline entry '", stderr);
      emit_stderr_sanitized(res->mutant.finding_id);
      fputs("' did not match current finding at ", stderr);
      emit_stderr_sanitized(res->mutant.file);
      fprintf(stderr, ":%u (", res->mutant.cand.edit.line);
      emit_stderr_sanitized(detail[0] ? detail : "metadata mismatch");
      fputs(") — not suppressing\n", stderr);
    }
  }
}

static void run_single_trial(const tmt_config *cfg,
                             const tmt_mutant *m,
                             const char *src_bytes, size_t src_len,
                             const char *baseline_cache,
                             const char *worker_dir,
                             const tmt_dep_graph *dep_graph,
                             const tmt_trace_entry *trace_entries, size_t trace_count,
                             bool reuse_proof_passed,
                             tmt_trial_result *out) {
  memset(out, 0, sizeof(*out));
  out->mutant = *m;
  double t0 = tmt_now_ms();

  if (m->cand.ignored && !cfg->audit_ignores) {
    out->verdict = TmtPulseTypes_classify_verdict(true, false, false, false, false, false, false, false, false);
    out->duration_ms = tmt_now_ms() - t0;
    return;
  }

  bool proof_passed = false, timed_out = false, grace_exited = false, grace_esc = false, fstar_abn_sig = false;
  if (reuse_proof_passed) {
    proof_passed = true;
    snprintf(out->detail, sizeof(out->detail), "reused Layer 1 proof verdict from checkpoint (--retest)");
  } else {
    if (!tmt_fstar_check_mutant(cfg, m, src_bytes, src_len, baseline_cache, worker_dir,
                                dep_graph, &proof_passed, &timed_out,
                                &grace_exited, &grace_esc, &fstar_abn_sig,
                                out->detail, sizeof(out->detail))) {
      out->infra_error = true;
      out->verdict = 7;
      out->duration_ms = tmt_now_ms() - t0;
      if (fstar_abn_sig) {
        tmt_run_after_abnormal_exit(cfg, m->finding_id, "signal");
      }
      return;
    }
    if (grace_exited) out->grace_exited = true;
    if (grace_esc) out->grace_escalated = true;
    if (timed_out) {
      tmt_run_after_abnormal_exit(cfg, m->finding_id, "timeout");
    }
  }
  out->proof_passed = proof_passed;

  if (!timed_out && proof_passed && !cfg->proof_only && cfg->test_cmd[0]) {
    bool test_failed = false, test_to = false, test_grace_ex = false, test_grace_esc = false, test_abn_sig = false;
    char test_error[256] = "";
    bool ok = tmt_c_run_test_cmd_on_mutant(cfg, m, src_bytes, src_len, worker_dir,
                                          &test_failed, &test_to,
                                          &test_grace_ex, &test_grace_esc, &test_abn_sig,
                                          test_error, sizeof(test_error));
#ifndef _WIN32
    if (g_tmt_interrupted != 0) return;
#endif
    if (!ok) {
      out->infra_error = true;
      out->test_ran = test_abn_sig;
      snprintf(out->detail, sizeof(out->detail), "%s", test_error[0] ? test_error :
               "failed to prepare isolated Layer 2 workspace");
      if (test_abn_sig) tmt_run_after_abnormal_exit(cfg, m->finding_id, "signal");
      if (test_error[0]) tmt_run_after_failed_trial(cfg, m->finding_id, test_abn_sig ? "signal" : "failed");
      out->verdict = 7;
      out->duration_ms = tmt_now_ms() - t0;
      return;
    }
    if (test_error[0]) snprintf(out->detail, sizeof(out->detail), "%s", test_error);
    out->test_ran = true;
    out->test_failed = test_failed;
    if (test_to) {
      out->test_timed_out = true;
      tmt_run_after_abnormal_exit(cfg, m->finding_id, "timeout");
      tmt_run_after_failed_trial(cfg, m->finding_id, "timeout");
      if (cfg->test_timeout_as_killed) {
        out->test_failed = true;
      } else {
        timed_out = true;
      }
    } else if (test_abn_sig) {
      tmt_run_after_abnormal_exit(cfg, m->finding_id, "signal");
      tmt_run_after_failed_trial(cfg, m->finding_id, "signal");
    } else if (test_failed) {
      tmt_run_after_failed_trial(cfg, m->finding_id, "failed");
    }
    if (test_grace_ex) out->grace_exited = true;
    if (test_grace_esc) out->grace_escalated = true;
    tmt_append_layer2_outcome(out->detail, sizeof(out->detail),
                              out->test_ran, out->test_failed, out->test_timed_out);
  }

  if (m->cand.ignored && cfg->audit_ignores) {
    if (timed_out) {
      out->verdict = 7;
      out->duration_ms = tmt_now_ms() - t0;
      return;
    }
    if (!out->proof_passed || out->test_failed) {
      out->ignored_killable = true;
      const char *by = !out->proof_passed ? "F* proof"
                                          : (out->test_timed_out ? "Layer 2 test timeout" : "Layer 2 test");
      snprintf(out->detail, sizeof(out->detail),
               "tmt:ignore hides killable mutation (killed by %s)", by);
    }
    out->verdict = 8;
    out->duration_ms = tmt_now_ms() - t0;
    return;
  }

  if (!timed_out && proof_passed && trace_count > 0) {
    tmt_c_enrich_with_trace(out, trace_entries, trace_count);
  }

  out->verdict = TmtPulseTypes_classify_verdict(
    false, timed_out, out->proof_passed,
    out->test_ran, out->test_failed,
    out->has_trace, out->reached, out->diverged, out->has_witness);
  out->duration_ms = tmt_now_ms() - t0;
}

static bool needs_retest_layer2(const tmt_config *cfg, const tmt_trial_result *prev) {
  return cfg->retest && prev && prev->proof_passed && !cfg->proof_only &&
         (cfg->test_cmd[0] || cfg->c_test_cmd[0]);
}

static void emit_progress(size_t done, size_t total, size_t attempts, size_t planned,
                          const char *verdict, double start_ms) {
  double elapsed_s = (tmt_now_ms() - start_ms) / 1000.0;
  if (elapsed_s < 0.0) elapsed_s = 0.0;
  if (attempts > 0 && attempts < planned && elapsed_s >= 0.2) {
    double eta_s = elapsed_s * (double)(planned - attempts) / (double)attempts;
    fprintf(stderr, "\r[%zu/%zu] %-14s (%.1fs elapsed, ~%.1fs left)   ",
            done, total, verdict ? verdict : "", elapsed_s, eta_s);
  } else {
    fprintf(stderr, "\r[%zu/%zu] %-14s (%.1fs)                        ",
            done, total, verdict ? verdict : "", elapsed_s);
  }
}

static void resolve_remaining_on_interrupt(const tmt_config *cfg,
                                           const tmt_mutant *mutants,
                                           const bool *sampled_prior,
                                           size_t start_idx, size_t mutant_count,
                                           const tmt_result_index *prior_killed,
                                           const tmt_result_index *checkpoint_done,
                                           const tmt_baseline_entry *baseline_entries,
                                           size_t baseline_count,
                                           tmt_result_list *results,
                                           size_t *evaluated_count,
                                           tmt_report_meta *report_meta) {
  for (size_t j = start_idx; j < mutant_count; j++) {
    memset(&results->items[j], 0, sizeof(results->items[j]));
    bool is_sampled = (sampled_prior && sampled_prior[j]);
    const tmt_trial_result *pk = (!mutants[j].cand.ignored && !is_sampled)
      ? find_prior_killed_result(prior_killed, mutants[j].finding_id, mutants[j].file_hash)
      : NULL;
    const tmt_trial_result *prev = (pk || is_sampled) ? NULL : find_checkpoint_result(checkpoint_done, mutants[j].finding_id);
    bool retest_l2 = (pk || is_sampled) ? false : needs_retest_layer2(cfg, prev);
    if (mutants[j].cand.ignored && !cfg->audit_ignores) {
      results->items[j].mutant = mutants[j];
      results->items[j].verdict = 8;
      (*evaluated_count)++;
    } else if (pk) {
      results->items[j] = *pk;
      results->items[j].mutant = mutants[j];
      results->items[j].skipped_from_prior = true;
      (*evaluated_count)++;
    } else if (prev && !retest_l2) {
      results->items[j] = *prev;
      results->items[j].mutant = mutants[j];
      report_meta->checkpoint_reused++;
      (*evaluated_count)++;
    } else {
      results->items[j].mutant = mutants[j];
      results->items[j].unevaluated = true;
      report_meta->unevaluated_count++;
    }
    apply_baseline_guard(baseline_entries, baseline_count, &results->items[j],
                         &report_meta->baseline_mismatched, cfg ? cfg->quiet : false);
  }
  report_meta->incomplete = true;
}

#ifdef _WIN32
typedef struct {
  tmt_config *config;
  const tmt_mutant *mutants;
  const uint32_t *mutant_file_idx;
  const loaded_file *loaded;
  const char *baseline_cache;
  const char *scratch_dir;
  const tmt_dep_graph *dep_graph;
  const tmt_trace_entry *trace_entries;
  size_t trace_count;
  const tmt_result_index *checkpoint_done;
  const tmt_result_index *prior_killed;
  const bool *sampled_prior;
  const char *ctx_hex;
  const char *proof_ctx_hex;
  bool allow_checkpoint_write;
  const tmt_baseline_entry *baseline_entries;
  size_t baseline_count;
  tmt_result_list *results;
  size_t mutant_count;
  size_t next_idx;
  size_t completed;
  size_t attempts, planned;
  size_t evaluated_count;
  size_t checkpoint_reused;
  size_t sampled_prior_killed;
  size_t sampled_prior_disagreed;
  size_t baseline_mismatched;
  double start_ms;
  bool any_infra_error;
  bool checkpoint_write_failed;
  CRITICAL_SECTION lock;
} win_pool_ctx;

typedef struct {
  win_pool_ctx *pool;
  uint32_t worker_id;
} win_worker_arg;

static DWORD WINAPI win_worker_main(LPVOID param) {
  win_worker_arg *wa = (win_worker_arg *)param;
  win_pool_ctx *p = wa->pool;
  char wdir[TMT_MAX_PATH];
  snprintf(wdir, sizeof(wdir), "%s\\worker-%u", p->scratch_dir, wa->worker_id);

  for (;;) {
    EnterCriticalSection(&p->lock);
    if (p->next_idx >= p->mutant_count) {
      LeaveCriticalSection(&p->lock);
      break;
    }
    size_t idx = p->next_idx++;
    LeaveCriticalSection(&p->lock);

    tmt_trial_result tr;
    bool is_sampled = (p->sampled_prior && p->sampled_prior[idx]);
    const tmt_trial_result *pk = (!p->mutants[idx].cand.ignored && !is_sampled)
      ? find_prior_killed_result(p->prior_killed, p->mutants[idx].finding_id, p->mutants[idx].file_hash)
      : NULL;
    const tmt_trial_result *prev = (pk || is_sampled) ? NULL : find_checkpoint_result(p->checkpoint_done, p->mutants[idx].finding_id);
    bool retest_l2 = (pk || is_sampled) ? false : needs_retest_layer2(p->config, prev);
    bool used_cp = false;
    if (pk) {
      tr = *pk;
      tr.mutant = p->mutants[idx];
      tr.skipped_from_prior = true;
    } else if (prev && !retest_l2) {
      tr = *prev;
      tr.mutant = p->mutants[idx];
      used_cp = true;
    } else {
      uint32_t fi = p->mutant_file_idx[idx];
      run_single_trial(p->config, &p->mutants[idx], p->loaded[fi].bytes, p->loaded[fi].len,
                       p->baseline_cache, wdir, p->dep_graph, p->trace_entries, p->trace_count,
                       retest_l2, &tr);
      if (is_sampled) annotate_sampled_prior(p->prior_killed, &tr, NULL);
    }

    EnterCriticalSection(&p->lock);
    p->results->items[idx] = tr;
    if (used_cp) p->checkpoint_reused++;
    if (is_sampled) {
      p->sampled_prior_killed++;
      if (tr.prior_disagreed) p->sampled_prior_disagreed++;
    }
    if (tr.infra_error) {
      p->any_infra_error = true;
      fprintf(stderr, "\nerror: infrastructure failure on %s (%s:%u): %s\n",
              p->mutants[idx].finding_id, p->mutants[idx].file, p->mutants[idx].cand.edit.line,
              tr.detail[0] ? tr.detail : "unknown error");
    } else if (!pk && (!prev || retest_l2) && p->allow_checkpoint_write && p->config->checkpoint_path[0]) {
      if (!tmt_checkpoint_append_ex(p->config->checkpoint_path, p->ctx_hex, p->proof_ctx_hex,
                                    &p->results->items[idx], p->config)) {
        if (!p->checkpoint_write_failed) {
          fprintf(stderr, "\nerror: failed to write checkpoint '%s'\n", p->config->checkpoint_path);
        }
        p->checkpoint_write_failed = true;
      }
    }
    apply_baseline_guard(p->baseline_entries, p->baseline_count, &p->results->items[idx],
                         &p->baseline_mismatched, p->config->quiet);
    if (!pk && !used_cp && (!tr.mutant.cand.ignored || p->config->audit_ignores)) p->attempts++;
    p->completed++;
    p->evaluated_count++;
    if (!p->config->quiet) {
      emit_progress(p->completed, p->mutant_count, p->attempts, p->planned,
                    tmt_verdict_name(p->results->items[idx].verdict), p->start_ms);
    }
    LeaveCriticalSection(&p->lock);
  }
  return 0;
}
#endif

static bool make_scratch_dir(char *out, size_t cap) {
#ifdef _WIN32
  char tmp_root[TMT_MAX_PATH];
  DWORD n = GetTempPathA((DWORD)sizeof(tmp_root), tmp_root);
  if (n == 0 || n >= sizeof(tmp_root)) return false;
  DWORD pid = GetCurrentProcessId();
  ULONGLONG tick = GetTickCount64();
  for (unsigned attempt = 0; attempt < 100; attempt++) {
    snprintf(out, cap, "%stmt-fstar-%lu-%llu-%u", tmp_root,
             (unsigned long)pid, (unsigned long long)tick, attempt);
    if (CreateDirectoryA(out, NULL)) return true;
  }
  return false;
#else
  const char *tmp_env = getenv("TMPDIR");
  char tpl[TMT_MAX_PATH];
  if (tmp_env && tmp_env[0] && strlen(tmp_env) < sizeof(tpl) - 32) {
    size_t tl = strlen(tmp_env);
    while (tl > 1 && tmp_env[tl - 1] == '/') tl--;
    snprintf(tpl, sizeof(tpl), "%.*s/tmt-pulse-XXXXXX", (int)tl, tmp_env);
  } else {
    snprintf(tpl, sizeof(tpl), "/tmp/tmt-pulse-XXXXXX");
  }
  char *d = mkdtemp(tpl);
  if (!d) return false;
  char absolute[PATH_MAX];
  if (!realpath(d, absolute) || strlen(absolute) >= cap) {
    rmdir(d);
    return false;
  }
  strcpy(out, absolute);
  return true;
#endif
}

static void ignore_sigpipe_for_output(void) {
#ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);
#endif
}

static bool flush_stdout_checked(void) {
  if (fflush(stdout) != 0 || ferror(stdout)) {
    fprintf(stderr, "error: failed to write output to stdout: %s\n",
            errno ? strerror(errno) : "I/O error");
    return false;
  }
  return true;
}

static void add_gate_reason(tmt_report_meta *meta, const char *reason) {
  if (!meta || !reason || !reason[0] || meta->gate_reason_count >= TMT_MAX_GATE_REASONS) return;
  snprintf(meta->gate_reasons[meta->gate_reason_count++], 96, "%s", reason);
}

static void apply_wt_diff_to_meta(const tmt_wt_diff_report *wt_diff, tmt_report_meta *meta) {
  if (!wt_diff || !meta) return;
  meta->wt_changed_count = wt_diff->remaining_created + wt_diff->modified_count;
  meta->wt_cleaned_count = wt_diff->cleaned_files;
  meta->wt_changed_file_count = wt_diff->sample_count < 20 ? wt_diff->sample_count : 20;
  for (size_t i = 0; i < meta->wt_changed_file_count; i++) {
    snprintf(meta->wt_changed_files[i], TMT_MAX_PATH, "%s", wt_diff->sample_paths[i]);
  }
}

/* A NULL stage means that the --baseline file could not be read. */
static void emit_baseline_failure_report(const tmt_config *cfg,
                                         const char *stage,
                                         const char *err_msg,
                                         const tmt_baseline_timing *timings,
                                         size_t timing_count,
                                         size_t mutant_count,
                                         bool checkpoint_read_failed,
                                         bool checkpoint_write_failed,
                                         const tmt_wt_snapshot *wt_snap) {
  tmt_wt_diff_report wt_diff;
  memset(&wt_diff, 0, sizeof(wt_diff));
  if (wt_snap && wt_snap->active) {
    tmt_wt_snapshot_reconcile(wt_snap, cfg ? cfg->clean_created : false, &wt_diff);
    tmt_wt_emit_diagnostics(&wt_diff, cfg ? cfg->clean_created : false,
                            cfg ? cfg->quiet : false, stderr);
  }
  fprintf(stderr, "error: %s\n", err_msg ? err_msg : "baseline failed");
  if (timings && timing_count > 0) {
    fprintf(stderr, "Baseline timings:\n");
    for (size_t i = 0; i < timing_count; i++) {
      if (strcmp(timings[i].status, "timeout") == 0) {
        fprintf(stderr, "  %s: >%.1fs (timed out)\n", timings[i].file, timings[i].duration_ms / 1000.0);
      } else {
        fprintf(stderr, "  %s: %.1fs (%s)\n", timings[i].file, timings[i].duration_ms / 1000.0, timings[i].status);
      }
    }
  }
  if (cfg && (cfg->format == TMT_FMT_JSON || cfg->format == TMT_FMT_MARKDOWN || cfg->format == TMT_FMT_SARIF)) {
    tmt_result_list empty_res = {0};
    tmt_report_meta meta;
    memset(&meta, 0, sizeof(meta));
    meta.check_dependents = cfg->check_dependents;
    meta.incomplete = true;
    meta.unevaluated_count = mutant_count;
    meta.baseline_failed = stage != NULL;
    snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "%s", stage ? stage : "");
    snprintf(meta.baseline_error, sizeof(meta.baseline_error), "%s", err_msg ? err_msg : "baseline failed");
    meta.baseline_timings = timings;
    meta.baseline_timing_count = timing_count;
    meta.has_gate = true;
    meta.gate_passed = false;
    uint32_t signal_number = 0;
#ifndef _WIN32
    signal_number = (uint32_t)g_tmt_interrupted;
#endif
    meta.gate_exit_code = (int)TmtPulseTypes_exit_code(signal_number, true, false, false);
    meta.gate_fail_on_gaps = cfg->fail_on_gaps;
    meta.gate_fail_on_spec_gaps = cfg->fail_on_spec_gaps;
    meta.gate_fail_on_timeout = cfg->fail_on_timeout;
    meta.gate_has_min_completion_rate = cfg->has_min_completion_rate;
    meta.gate_min_completion_rate = cfg->min_completion_rate;
    if (signal_number != 0) add_gate_reason(&meta, "interrupted");
    add_gate_reason(&meta, stage ? "baseline_failed" : "baseline_read_failed");
    if (checkpoint_read_failed) add_gate_reason(&meta, "checkpoint_read_failed");
    if (checkpoint_write_failed) add_gate_reason(&meta, "checkpoint_write_failed");
    if (!stage && mutant_count > 0) add_gate_reason(&meta, "unevaluated");
    apply_wt_diff_to_meta(&wt_diff, &meta);
    ignore_sigpipe_for_output();
    tmt_report_emit_ex(cfg, &empty_res, &meta, stdout);
    (void)flush_stdout_checked();
  }
}

int main(int argc, char **argv) {
  tmt_config *cfg_ptr = (tmt_config *)calloc(1, sizeof(tmt_config));
  if (!cfg_ptr) {
    fprintf(stderr, "error: out of memory allocating config\n");
    return 1;
  }
#define cfg (*cfg_ptr)
  tmt_config_init(&cfg);
  if (!tmt_argv_has_no_config(argc, argv)) {
    static const char *const config_names[] = { "targeted-mutation-fstar.json", "targeted-mutation-pulse.json" };
    for (size_t i = 0; i < sizeof(config_names) / sizeof(config_names[0]); i++) {
      /* Only an absent file falls through. The loader reports a directory, a dangling
         link, or a file that cannot be examined. */
      struct stat st;
      if (TMT_PATH_ABSENT(config_names[i], st)) continue;
      cfg.project_config = config_names[i];
      tmt_config_load_project_file(&cfg, config_names[i]);
      break;
    }
  }

  char err[512] = "";
  if (!tmt_config_parse_args(&cfg, argc, argv, err, sizeof(err))) {
    /* Parsing can fail after an input or output has already been named. */
    tmt_validate_output_paths(&cfg, NULL, NULL, 0);
    fprintf(stderr, "error: %s\n", err);
    return 1;
  }
  if (cfg.cmd_help) {
    ignore_sigpipe_for_output();
    tmt_print_help(stdout);
    bool ok = flush_stdout_checked();
    free(cfg_ptr);
    return ok ? 0 : 1;
  }
  if (cfg.cmd_list_rules) {
    ignore_sigpipe_for_output();
    tmt_print_rules(stdout);
    bool ok = flush_stdout_checked();
    free(cfg_ptr);
    return ok ? 0 : 1;
  }
  if (cfg.cmd_version) {
    ignore_sigpipe_for_output();
    printf("targeted-mutation-fstar %s\n", TMT_VERSION);
    bool ok = flush_stdout_checked();
    free(cfg_ptr);
    return ok ? 0 : 1;
  }
  /* --help, --version, and --list-rules stay available with a broken project config. */
  tmt_config_autodiscover(&cfg);
  char exe[TMT_MAX_PATH];
  bool have_fstar = tmt_check_executable_available(cfg.fstar_exe, exe, err, sizeof(err));
  if (have_fstar) {
#ifndef _WIN32
    if (exe[0] != '/') {
      int n = snprintf(cfg.fstar_exe, sizeof(cfg.fstar_exe), "%s/%s", cfg.work_root, exe);
      if (n < 0 || (size_t)n >= sizeof(cfg.fstar_exe)) return 1;
    } else {
      strcpy(cfg.fstar_exe, exe);
    }
#else
    strcpy(cfg.fstar_exe, exe);
#endif
  }
  err[0] = 0;
  if (!tmt_validate_output_paths(&cfg, NULL, err, sizeof(err))) {
    fprintf(stderr, "error: %s\n", err);
    free(cfg_ptr);
    return 1;
  }
  if (cfg.config_load_failed) {
    fprintf(stderr, "error: %s (pass --no-config to ignore the project config)\n", cfg.config_load_error);
    free(cfg_ptr);
    return 1;
  }
  if (cfg.cmd_explain) {
    if (!cfg.explain_query[0]) {
      fprintf(stderr, "error: explain requires a finding ID or FILE:LINE[:COL] query\n");
      free(cfg_ptr);
      return 1;
    }
    char *report_data = NULL;
    size_t report_len = 0;
    const size_t max_report_bytes = 64U * 1024U * 1024U;
    if (cfg.explain_from[0] && strcmp(cfg.explain_from, "-") != 0) {
      FILE *rfp = fopen(cfg.explain_from, "rb");
      if (!rfp) {
        fprintf(stderr, "error: cannot read report file '%s'\n", cfg.explain_from);
        free(cfg_ptr);
        return 1;
      }
      bool overflow = false;
      report_data = tmt_read_stream_all(rfp, max_report_bytes, &report_len, &overflow);
      fclose(rfp);
      if (!report_data) {
        fprintf(stderr, "error: %s '%s'\n",
                overflow ? "report file exceeds 64 MiB limit:" : "cannot read report file",
                cfg.explain_from);
        free(cfg_ptr);
        return 1;
      }
    } else {
#ifdef _WIN32
      bool stdin_is_tty = (_isatty(_fileno(stdin)) != 0);
      if (!stdin_is_tty) _setmode(_fileno(stdin), _O_BINARY);
#else
      bool stdin_is_tty = (isatty(STDIN_FILENO) != 0);
#endif
      if (stdin_is_tty) {
        fprintf(stderr, "error: explain requires --from REPORT.json or a JSON report piped on stdin\n");
        free(cfg_ptr);
        return 1;
      }
      bool overflow = false;
      report_data = tmt_read_stream_all(stdin, max_report_bytes, &report_len, &overflow);
      if (!report_data) {
        fprintf(stderr, "error: %s\n",
                overflow ? "stdin JSON report exceeds 64 MiB limit" : "failed to read JSON report from stdin");
        free(cfg_ptr);
        return 1;
      }
    }
    ignore_sigpipe_for_output();
    int rc = tmt_explain_from_json(&cfg, report_data, report_len, cfg.explain_query, stdout, stderr);
    if (!flush_stdout_checked() && rc == 0) rc = 1;
    free(report_data);
    free(cfg_ptr);
    return rc;
  }

  if (cfg.since_rev[0]) {
    if (!tmt_load_git_diff_lines(&cfg, cfg.since_rev, err, sizeof(err))) {
      fprintf(stderr, "error: %s\n", err);
      return 1;
    }
  }

  char (*files)[TMT_MAX_PATH] = (char (*)[TMT_MAX_PATH])calloc(TMT_MAX_FILES, TMT_MAX_PATH);
  if (!files) {
    fprintf(stderr, "error: out of memory allocating file list\n");
    return 1;
  }
  uint32_t file_count = 0;
  bool files_overflow = false;
  tmt_collect_stats collect_stats;
  memset(&collect_stats, 0, sizeof(collect_stats));
  collect_stats.keys = calloc(TMT_MAX_FILES, TMT_MAX_PATH);
  if (!collect_stats.keys) return 1;
  if (cfg.target_count == 0) {
    tmt_collect_fst_files_in_root(cfg.work_root, ".", files, &file_count, TMT_MAX_FILES, &files_overflow, &collect_stats);
  } else {
    for (uint32_t i = 0; i < cfg.target_count; i++) {
      tmt_collect_stats ts;
      memset(&ts, 0, sizeof(ts));
      ts.keys = collect_stats.keys;
      if (!tmt_collect_fst_files_in_root(cfg.work_root, cfg.targets[i], files, &file_count, TMT_MAX_FILES, &files_overflow, &ts)) {
        fprintf(stderr, "error: cannot access target '%s'\n", cfg.targets[i]);
        free(files);
        return 1;
      }
      collect_stats.fsti_count += ts.fsti_count;
      collect_stats.explicit_fsti_targets += ts.explicit_fsti_targets;
      collect_stats.explicit_non_fst_targets += ts.explicit_non_fst_targets;
      if (ts.fst_count == 0 && !files_overflow && cfg.target_count > 1) {
        if (ts.explicit_fsti_targets > 0) {
          fprintf(stderr, "warning: target '%s' skipped (.fsti interface files are not mutated; pass .fst implementation files)\n",
                  cfg.targets[i]);
        } else if (ts.explicit_non_fst_targets > 0) {
          fprintf(stderr, "warning: target '%s' skipped (only .fst implementation files are mutated)\n",
                  cfg.targets[i]);
        } else if (ts.fsti_count > 0) {
          fprintf(stderr, "warning: target '%s' skipped (found %u .fsti interface file%s but no .fst implementation files)\n",
                  cfg.targets[i], ts.fsti_count, ts.fsti_count == 1 ? "" : "s");
        } else {
          fprintf(stderr, "warning: target '%s' skipped (no .fst files found)\n",
                  cfg.targets[i]);
        }
      }
    }
  }
  cfg.source_files = files;
  cfg.source_count = file_count;
  if (!tmt_validate_output_paths(&cfg, NULL, err, sizeof(err))) {
    fprintf(stderr, "error: %s\n", err);
    return 1;
  }
  if (files_overflow) {
    fprintf(stderr, "error: target file count exceeded limit (%d .fst files)\n", TMT_MAX_FILES);
    free(files);
    return 1;
  }
  if (file_count == 0) {
    bool explicit_fsti_only = (collect_stats.explicit_fsti_targets > 0 &&
                               collect_stats.explicit_non_fst_targets == 0 &&
                               cfg.target_count == collect_stats.explicit_fsti_targets);
    if (explicit_fsti_only) {
      fputs("error: no .fst files found in ", stderr);
    } else if (collect_stats.fsti_count > 0) {
      fputs("error: no .fst files found under ", stderr);
    } else if (collect_stats.explicit_non_fst_targets > 0) {
      fputs("error: no .fst files found in ", stderr);
    } else {
      fputs("error: no .fst files found under ", stderr);
    }
    if (cfg.target_count == 0) {
      fputs("'.'", stderr);
    } else {
      uint32_t shown = cfg.target_count < 3 ? cfg.target_count : 3;
      for (uint32_t i = 0; i < shown; i++) {
        fprintf(stderr, "%s'%s'", i > 0 ? ", " : "", cfg.targets[i]);
      }
      if (cfg.target_count > shown) {
        fprintf(stderr, " (+%u more)", cfg.target_count - shown);
      }
    }
    if (explicit_fsti_only) {
      fputs(" (.fsti interface files are not mutated; pass .fst implementation files)\n", stderr);
    } else if (collect_stats.fsti_count > 0) {
      fprintf(stderr, " (found %u .fsti interface file%s; only .fst implementation files are mutated)\n",
              collect_stats.fsti_count, collect_stats.fsti_count == 1 ? "" : "s");
    } else if (collect_stats.explicit_non_fst_targets > 0) {
      fputs(" (only .fst implementation files are mutated)\n", stderr);
    } else {
      fputc('\n', stderr);
    }
    free(files);
    return 1;
  }

  /* Keep the original path for --lines, diagnostics and F* include lookup. */
  target_file *sorted = calloc(file_count, sizeof(*sorted));
  if (!sorted) {
    fprintf(stderr, "error: out of memory sorting targets\n");
    free(files);
    return 1;
  }
  for (uint32_t i = 0; i < file_count; i++) {
    strcpy(sorted[i].key, collect_stats.keys[i]);
    memcpy(sorted[i].path, files[i], TMT_MAX_PATH);
    sorted[i].input_index = i;
  }
  free(collect_stats.keys);
  qsort(sorted, file_count, sizeof(*sorted), cmp_file_path);
  uint32_t input_index[TMT_MAX_FILES];
  for (uint32_t i = 0; i < file_count; i++) {
    input_index[i] = sorted[i].input_index;
    memcpy(files[i], sorted[i].path, TMT_MAX_PATH);
  }
  free(sorted);
  for (uint32_t k = 0; k < cfg.line_filter_count; k++) {
    tmt_line_filter *filter = &cfg.line_filters[k];
    if (tmt_file_exists(filter->file)) {
      tmt_normalize_display_path(cfg.work_root, filter->file, filter->key, sizeof(filter->key));
    }
  }
  bool monitor_inputs = !cfg.cmd_list && (cfg.checkpoint_path[0] || cfg.baseline_out[0]);
  if (!have_fstar && !cfg.cmd_list && cfg.checkpoint_path[0] && cfg.checkpoint_reset_on_mismatch && !cfg.report_only) {
    tmt_check_executable_available(cfg.fstar_exe, NULL, err, sizeof(err));
    fprintf(stderr, "error: %s\n", err);
    return 1;
  }
  uint64_t proof_inputs = tmt_fnv1a64_init();
  if (!tmt_fstar_prepare(&cfg, err, sizeof(err)) ||
      !tmt_hash_proof_inputs(&cfg, monitor_inputs ? &proof_inputs : NULL, err, sizeof(err)) ||
      !tmt_validate_output_paths(&cfg, NULL, err, sizeof(err))) {
    fprintf(stderr, "error: %s\n", err);
    return 1;
  }

  /* Apply --exclude glob patterns (preserve excluded file dirs in F* include paths for dependencies) */
  if (cfg.exclude_pattern_count > 0) {
    uint32_t kept_files = 0;
    for (uint32_t fi = 0; fi < file_count; fi++) {
      char canonical[TMT_MAX_PATH];
      tmt_normalize_display_path(cfg.work_root, files[fi], canonical, sizeof(canonical));
      if (!tmt_path_excluded(&cfg, files[fi], canonical)) {
        if (kept_files != fi) {
          input_index[kept_files] = input_index[fi];
          memcpy(files[kept_files], files[fi], TMT_MAX_PATH);
        }
        kept_files++;
      }
    }
    file_count = kept_files;
    if (file_count == 0) {
      fprintf(stderr, "error: no .fst files remain after --exclude filtering\n");
      free(files);
      return 1;
    }
  }

  loaded_file *loaded = (loaded_file *)calloc(file_count, sizeof(loaded_file));
  uint32_t cand_cap = 4096;
  TmtPulseTypes_candidate *cand_buf = (TmtPulseTypes_candidate *)calloc(cand_cap, sizeof(*cand_buf));
  if (!loaded || !cand_buf) {
    fprintf(stderr, "error: out of memory\n");
    free(files); free(loaded); free(cand_buf);
    return 1;
  }

  tmt_mutant *mutants = NULL;
  size_t mutant_count = 0, mutant_cap = 0;
  uint32_t *mutant_file_idx = NULL;
  bool fn_found[32];
  memset(fn_found, 0, sizeof(fn_found));
  bool line_file_matched[TMT_MAX_LINE_FILTERS];
  uint32_t line_file_min_lines[TMT_MAX_LINE_FILTERS];
  memset(line_file_matched, 0, sizeof(line_file_matched));
  memset(line_file_min_lines, 0, sizeof(line_file_min_lines));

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
    char file_hash_hex[17];
    snprintf(file_hash_hex, sizeof(file_hash_hex), "%016llx",
             (unsigned long long)tmt_fnv1a64(loaded[fi].bytes, loaded[fi].len));
    char mod_name[128];
    tmt_extract_module_name(loaded[fi].bytes, loaded[fi].len, mod_name, sizeof(mod_name));

    tmt_file_index fidx;
    if (!tmt_file_index_build(&fidx, loaded[fi].bytes, loaded[fi].len)) {
      fprintf(stderr, "error: out of memory indexing '%s'\n", files[fi]);
      return 1;
    }
    tmt_warn_invalid_ignore_directives(&fidx, files[fi], stderr);
    tmt_warn_unused_ignore_directives(&fidx, files[fi], cand_buf, n,
                                      loaded[fi].bytes, loaded[fi].len, stderr);

    /* Track which explicit --fn and --lines selectors matched target files */
    for (uint32_t k = 0; k < cfg.fn_filter_count; k++) {
      if (fn_found[k]) continue;
      for (size_t j = 0; j < fidx.fn_count; j++) {
        if (strcmp(fidx.fns[j].name, cfg.fn_filters[k]) == 0) {
          fn_found[k] = true;
          break;
        }
      }
    }
    uint32_t actual_lines = 0;
    if (loaded[fi].len > 0) {
      actual_lines = (uint32_t)fidx.line_count;
      if (actual_lines > 0 && loaded[fi].bytes[loaded[fi].len - 1] == '\n') {
        actual_lines--;
      }
    }
    for (uint32_t k = 0; k < cfg.line_filter_count; k++) {
      if (!cfg.line_filters[k].is_explicit) continue;
      const char *lf_file = cfg.line_filters[k].file;
      if (tmt_line_file_matches(files[fi], lf_file) ||
          tmt_line_file_matches(canonical, lf_file) ||
          !strcmp(canonical, cfg.line_filters[k].key)) {
        if (!line_file_matched[k] || actual_lines < line_file_min_lines[k]) {
          line_file_min_lines[k] = actual_lines;
        }
        line_file_matched[k] = true;
      }
    }

    for (uint32_t ci = 0; ci < n; ci++) {
      TmtPulseTypes_candidate *c = &cand_buf[ci];
      if (!tmt_rule_selected(&cfg, c->rule_id)) continue;
      if (!tmt_line_selected(&cfg, files[fi], c->edit.line) &&
          !tmt_line_selected(&cfg, canonical, c->edit.line)) continue;

      char fn_name[128];
      tmt_file_index_enclosing_fn(&fidx, c->edit.first, fn_name, sizeof(fn_name));
      if (!tmt_fn_selected(&cfg, fn_name)) continue;

      char orig[64], repl[64];
      if (!tmt_compute_replacement(c, loaded[fi].bytes, loaded[fi].len,
                                   orig, sizeof(orig), repl, sizeof(repl))) {
        if (c->rule_id == 18)
          fprintf(stderr, "%s:%u:%u: warning: skipping boolean-rhs-negate/v1: ambiguous or oversized right operand\n",
                  files[fi], c->edit.line, c->edit.col);
        continue;
      }
      if (c->rule_id == 18) c->edit.last = c->edit.first + (uint32_t)strlen(orig);

      if (mutant_count >= mutant_cap) {
        size_t ncap = mutant_cap ? mutant_cap * 2 : 128;
        tmt_mutant *nm = (tmt_mutant *)realloc(mutants, ncap * sizeof(*nm));
        uint32_t *nfi = (uint32_t *)realloc(mutant_file_idx, ncap * sizeof(*nfi));
        if (!nm || !nfi) {
          fprintf(stderr, "error: out of memory growing mutant list\n");
          if (nm) mutants = nm;
          if (nfi) mutant_file_idx = nfi;
          tmt_file_index_free(&fidx);
          return 1;
        }
        mutants = nm;
        mutant_file_idx = nfi;
        mutant_cap = ncap;
      }
      tmt_mutant *m = &mutants[mutant_count];
      memset(m, 0, sizeof(*m));
      snprintf(m->file, sizeof(m->file), "%s", files[fi]);
      snprintf(m->canonical_file, sizeof(m->canonical_file), "%s", canonical);
      snprintf(m->module_name, sizeof(m->module_name), "%s", mod_name);
      snprintf(m->enclosing_fn, sizeof(m->enclosing_fn), "%s", fn_name);
      tmt_file_index_source_line(&fidx, c->edit.line, m->source_line, sizeof(m->source_line));
      tmt_hash_source_line_normalized(&fidx, c->edit.line, m->source_line_hash, sizeof(m->source_line_hash));
      m->index_in_file = ci;
      m->cand = *c;
      m->equal_endpoints = tmt_equal_endpoints(&fidx, c);
      if (cfg.pal_equivalence) m->pal_hint = tmt_pal_equivalence_hint(&fidx, c, repl);
      if (m->cand.ignored) {
        m->cand.ignored = tmt_ignore_matches_candidate(&fidx, c->edit.line, c->edit.col,
                                                       c->rule_id, repl);
      }
      snprintf(m->original_text, sizeof(m->original_text), "%s", orig);
      snprintf(m->replacement_text, sizeof(m->replacement_text), "%s", repl);
      snprintf(m->file_hash, sizeof(m->file_hash), "%s", file_hash_hex);
      tmt_make_finding_id(canonical, c, orig, repl, m->finding_id, sizeof(m->finding_id));
      mutant_file_idx[mutant_count] = fi;
      mutant_count++;
    }
    tmt_file_index_free(&fidx);
  }
  free(cand_buf);

  /* Validate explicit --fn and --lines selectors before proceeding */
  for (uint32_t k = 0; k < cfg.fn_filter_count; k++) {
    if (!fn_found[k]) {
      fprintf(stderr, "error: function '%s' not found in target file(s)\n", cfg.fn_filters[k]);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
  }
  for (uint32_t k = 0; k < cfg.line_filter_count; k++) {
    if (!cfg.line_filters[k].is_explicit) continue;
    if (!line_file_matched[k]) {
      fprintf(stderr, "error: --lines file '%s' did not match any target .fst file\n",
              cfg.line_filters[k].file);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
    if (cfg.line_filters[k].start_line > line_file_min_lines[k] ||
        cfg.line_filters[k].end_line > line_file_min_lines[k]) {
      if (cfg.line_filters[k].start_line == cfg.line_filters[k].end_line) {
        fprintf(stderr, "error: --lines '%s:%u' exceeds file length (%u lines)\n",
                cfg.line_filters[k].file, cfg.line_filters[k].start_line, line_file_min_lines[k]);
      } else {
        fprintf(stderr, "error: --lines '%s:%u-%u' exceeds file length (%u lines)\n",
                cfg.line_filters[k].file, cfg.line_filters[k].start_line,
                cfg.line_filters[k].end_line, line_file_min_lines[k]);
      }
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
  }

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

  if (mutant_count == 0) {
    if (cfg.require_candidates) {
      fprintf(stderr, "error: zero mutation candidates selected (--require-candidates)\n");
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
    if (!cfg.quiet) {
      if (cfg.fn_filter_count > 0 || cfg.has_line_scope || cfg.only_rule_count > 0 ||
          cfg.exclude_rule_count > 0 || cfg.shard_total > 0) {
        fprintf(stderr, "note: target scope matched, but 0 mutation candidates matched active rules/filters\n");
      } else if (!cfg.include_specs) {
        fprintf(stderr, "note: 0 executable mutation candidates found across %u .fst file%s (specification/proof regions are skipped by default; pass --include-specs to include them)\n",
                file_count, file_count == 1 ? "" : "s");
      }
    }
  }

  /* Validate and load --skip-killed-from reports BEFORE list output or mutating any checkpoint file */
  tmt_result_index prior_killed = {0};
  for (uint32_t pi = 0; pi < cfg.skip_killed_from_count; pi++) {
    if (!tmt_prior_report_load_killed(cfg.skip_killed_from[pi], &prior_killed, err, sizeof(err))) {
      fprintf(stderr, "error: %s\n", err);
      free(prior_killed.heads); free(prior_killed.rows.items);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      free(cfg_ptr);
      return 1;
    }
  }

  bool *sampled_prior = (bool *)calloc(mutant_count ? mutant_count : 1, sizeof(bool));
  if (!sampled_prior) {
    fprintf(stderr, "error: out of memory allocating sample flags\n");
    free(prior_killed.heads); free(prior_killed.rows.items);
    for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
    free(files); free(loaded); free(mutants); free(mutant_file_idx);
    free(cfg_ptr);
    return 1;
  }
  size_t sampled_prior_count = 0;
  if (!select_sampled_prior_killed(mutants, mutant_count, &prior_killed,
                                   cfg.sample_prior_killed, sampled_prior, &sampled_prior_count)) {
    fprintf(stderr, "error: out of memory allocating sample candidates\n");
    free(sampled_prior);
    free(prior_killed.heads); free(prior_killed.rows.items);
    for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
    free(files); free(loaded); free(mutants); free(mutant_file_idx);
    free(cfg_ptr);
    return 1;
  }

  /* --list mode with JSON / JSONL / Markdown / text support (SARIF rejected) */
  if (cfg.cmd_list) {
    if (cfg.format == TMT_FMT_SARIF) {
      fprintf(stderr, "error: --format sarif is only supported for 'analyze' (list supports: text, json, jsonl, markdown)\n");
      free(sampled_prior);
      free(prior_killed.heads); free(prior_killed.rows.items);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      free(cfg_ptr);
      return 1;
    }
    size_t prior_killed_hits = 0;
    for (size_t i = 0; i < mutant_count; i++) {
      if (!mutants[i].cand.ignored && !sampled_prior[i] &&
          find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL) {
        prior_killed_hits++;
      }
    }
    ignore_sigpipe_for_output();
    if (cfg.format == TMT_FMT_JSON) {
      printf("{\"schemaVersion\":%d,\"count\":%zu", TMT_SCHEMA_VERSION, mutant_count);
      if (cfg.skip_killed_from_count > 0) {
        printf(",\"priorKilledCount\":%zu", prior_killed_hits);
        if (cfg.sample_prior_killed > 0 || sampled_prior_count > 0) {
          printf(",\"sampledPriorKilledCount\":%zu", sampled_prior_count);
        }
        printf(",\"remainingCount\":%zu", mutant_count - prior_killed_hits);
      }
      printf(",\"candidates\":[\n");
      for (size_t i = 0; i < mutant_count; i++) {
        bool is_sampled = sampled_prior[i];
        bool pk = !mutants[i].cand.ignored && !is_sampled &&
                  find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL;
        fputs("  {\"id\":", stdout);
        tmt_json_escape(stdout, mutants[i].finding_id);
        fputs(",\"file\":", stdout);
        tmt_json_escape(stdout, mutants[i].file);
        printf(",\"line\":%u,\"column\":%u,\"rule\":",
               mutants[i].cand.edit.line, mutants[i].cand.edit.col);
        tmt_json_escape(stdout, tmt_rule_name(mutants[i].cand.rule_id));
        fputs(",\"original\":", stdout);
        tmt_json_escape(stdout, mutants[i].original_text);
        fputs(",\"replacement\":", stdout);
        tmt_json_escape(stdout, mutants[i].replacement_text);
        list_hint_fields(&mutants[i]);
        if (mutants[i].enclosing_fn[0]) {
          fputs(",\"enclosingFn\":", stdout);
          tmt_json_escape(stdout, mutants[i].enclosing_fn);
        }
        printf(",\"ignored\":%s", mutants[i].cand.ignored ? "true" : "false");
        if (pk) fputs(",\"priorKilled\":true", stdout);
        if (is_sampled) fputs(",\"sampledPriorKilled\":true", stdout);
        printf("}%s\n", i + 1 < mutant_count ? "," : "");
      }
      printf("]}\n");
    } else if (cfg.format == TMT_FMT_JSONL) {
      for (size_t i = 0; i < mutant_count; i++) {
        bool is_sampled = sampled_prior[i];
        bool pk = !mutants[i].cand.ignored && !is_sampled &&
                  find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL;
        fputs("{\"id\":", stdout);
        tmt_json_escape(stdout, mutants[i].finding_id);
        fputs(",\"file\":", stdout);
        tmt_json_escape(stdout, mutants[i].file);
        printf(",\"line\":%u,\"column\":%u,\"rule\":",
               mutants[i].cand.edit.line, mutants[i].cand.edit.col);
        tmt_json_escape(stdout, tmt_rule_name(mutants[i].cand.rule_id));
        fputs(",\"original\":", stdout);
        tmt_json_escape(stdout, mutants[i].original_text);
        fputs(",\"replacement\":", stdout);
        tmt_json_escape(stdout, mutants[i].replacement_text);
        list_hint_fields(&mutants[i]);
        if (mutants[i].enclosing_fn[0]) {
          fputs(",\"enclosingFn\":", stdout);
          tmt_json_escape(stdout, mutants[i].enclosing_fn);
        }
        printf(",\"ignored\":%s", mutants[i].cand.ignored ? "true" : "false");
        if (pk) fputs(",\"priorKilled\":true", stdout);
        if (is_sampled) fputs(",\"sampledPriorKilled\":true", stdout);
        fputs("}\n", stdout);
      }
    } else if (cfg.format == TMT_FMT_MARKDOWN) {
      printf("# Mutation Candidates\n\n");
      if (mutant_count == 0) {
        printf("No mutation candidates selected.\n");
      } else {
        printf("| File | Location | Rule | Mutation | Function | Status |\n");
        printf("|---|---|---|---|---|---|\n");
        for (size_t i = 0; i < mutant_count; i++) {
          bool is_sampled = sampled_prior[i];
          bool pk = !mutants[i].cand.ignored && !is_sampled &&
                    find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL;
          const char *status = mutants[i].cand.ignored ? "ignored"
                                                       : (is_sampled ? "sample-prior-killed"
                                                                     : (pk ? "prior-killed" : "active"));
          fputs("| ", stdout);
          tmt_md_code_span_cell(stdout, mutants[i].file);
          printf(" | %u:%u | ", mutants[i].cand.edit.line, mutants[i].cand.edit.col);
          tmt_md_code_span_cell(stdout, tmt_rule_name(mutants[i].cand.rule_id));
          fputs(" | ", stdout);
          tmt_md_code_span_cell(stdout, mutants[i].original_text);
          fputs(" -> ", stdout);
          tmt_md_code_span_cell(stdout, mutants[i].replacement_text);
          fputs(" | ", stdout);
          if (mutants[i].enclosing_fn[0]) {
            tmt_md_escape_cell(stdout, mutants[i].enclosing_fn);
          } else {
            fputc('-', stdout);
          }
          printf(" | %s |\n", status);
        }
      }
      if (cfg.skip_killed_from_count > 0) {
        if (sampled_prior_count > 0) {
          printf("\nTotal: %zu candidates across %u files (%zu prior-killed, %zu sampled-prior, %zu remaining)\n",
                 mutant_count, file_count, prior_killed_hits, sampled_prior_count, mutant_count - prior_killed_hits);
        } else {
          printf("\nTotal: %zu candidates across %u files (%zu prior-killed, %zu remaining)\n",
                 mutant_count, file_count, prior_killed_hits, mutant_count - prior_killed_hits);
        }
      } else {
        printf("\nTotal: %zu candidates across %u files\n", mutant_count, file_count);
      }
    } else {
      for (size_t i = 0; i < mutant_count; i++) {
        bool is_sampled = sampled_prior[i];
        bool pk = !mutants[i].cand.ignored && !is_sampled &&
                  find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL;
        printf("%s:%u:%u  %s  `%s` -> `%s`%s%s%s\n",
               mutants[i].file, mutants[i].cand.edit.line, mutants[i].cand.edit.col,
               tmt_rule_name(mutants[i].cand.rule_id),
               mutants[i].original_text, mutants[i].replacement_text,
               mutants[i].cand.ignored ? "  [ignored]" : "",
               pk ? "  [prior-killed]" : "",
               is_sampled ? "  [sample-prior-killed]" : "");
      }
      if (cfg.skip_killed_from_count > 0) {
        if (sampled_prior_count > 0) {
          printf("Total: %zu candidates across %u files (%zu prior-killed, %zu sampled-prior, %zu remaining)\n",
                 mutant_count, file_count, prior_killed_hits, sampled_prior_count, mutant_count - prior_killed_hits);
        } else {
          printf("Total: %zu candidates across %u files (%zu prior-killed, %zu remaining)\n",
                 mutant_count, file_count, prior_killed_hits, mutant_count - prior_killed_hits);
        }
      } else {
        printf("Total: %zu candidates across %u files\n", mutant_count, file_count);
      }
    }
    bool list_io_ok = flush_stdout_checked();
    free(sampled_prior);
    free(prior_killed.heads); free(prior_killed.rows.items);
    for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
    free(files); free(loaded); free(mutants); free(mutant_file_idx);
    for (size_t i = 0; i < cfg.proof_input_count; i++) free(cfg.proof_inputs[i]);
    free(cfg.proof_inputs);
    free(cfg_ptr);
    return list_io_ok ? 0 : 1;
  }

  /* Compute Layer 1 proof context fingerprint (`proof_ctx_hex`) and full context fingerprint (`ctx_hex`) */
  uint64_t ph = tmt_fnv1a64_init();
  for (uint32_t fi = 0; fi < file_count; fi++) {
    char cpath[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg.work_root, loaded[fi].path, cpath, sizeof(cpath));
    ph = tmt_fnv1a64_update(ph, cpath, strlen(cpath));
    ph = tmt_fnv1a64_update(ph, loaded[fi].bytes, loaded[fi].len);
  }
  if (cfg.checkpoint_path[0]) ph = tmt_fnv1a64_update(ph, (const char *)&proof_inputs, sizeof(proof_inputs));
  for (int i = 0; i < cfg.extra_argc; i++) {
    const char *arg = cfg.extra_argv[i];
    size_t root_len = strlen(cfg.work_root);
    if (!strncmp(arg, cfg.work_root, root_len) && arg[root_len] == '/') arg += root_len + 1;
    ph = tmt_fnv1a64_update(ph, arg, strlen(arg) + 1);
  }
  if (cfg.cache_dir[0]) {
    ph = tmt_fnv1a64_update(ph, "\0cache:", 7);
    char cache[TMT_MAX_PATH];
    tmt_normalize_display_path(cfg.work_root, cfg.cache_dir, cache, sizeof(cache));
    ph = tmt_fnv1a64_update(ph, cache, strlen(cache) + 1);
  }
  for (uint32_t ci = 0; ci < cfg.checkpoint_input_count; ci++) {
    const char *ipath = cfg.checkpoint_inputs[ci];
    uint64_t fdigest = 0, fsize = 0;
    tmt_hash_file_status st = tmt_hash_file_digest(ipath, &fdigest, &fsize);
    if (st == TMT_HASH_ERROR) {
      fprintf(stderr, "error: cannot read --checkpoint-input '%s' (must be a readable regular file)\n", ipath);
      free(sampled_prior);
      free(prior_killed.heads); free(prior_killed.rows.items);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      free(cfg_ptr);
      return 1;
    }
    char ihdr[96];
    int ihl = snprintf(ihdr, sizeof(ihdr), "CI:%zu:%llu:%016llx:%d:",
                       strlen(ipath), (unsigned long long)fsize,
                       (unsigned long long)fdigest, (int)st);
    if (ihl > 0) ph = tmt_fnv1a64_update(ph, ihdr, (size_t)ihl);
    ph = tmt_fnv1a64_update(ph, ipath, strlen(ipath));
    ph = tmt_fnv1a64_update(ph, "\0", 1);
  }
  char pcfg_bits[128];
  int pcbl = snprintf(pcfg_bits, sizeof(pcfg_bits),
                      cfg.audit_ignores ? "v9p-audit:%s:%u:%u:%d:%d:%d:%d" : "v9p:%s:%u:%u:%d:%d:%d:%d",
                      TMT_VERSION,
                      cfg.z3rlimit, cfg.timeout_sec,
                      cfg.fast_fn ? 1 : 0, cfg.no_fast_stage ? 1 : 0,
                      cfg.full_mutators ? 1 : 0, cfg.check_dependents ? 1 : 0);
  if (pcbl > 0) ph = tmt_fnv1a64_update(ph, pcfg_bits, (size_t)pcbl);
  if (cfg.include_specs) {
    ph = tmt_fnv1a64_update(ph, ":specs=1", 8);
  }
  for (uint32_t ii = 0; ii < cfg.proof_dir_count; ii++) {
    char raw_inc[TMT_MAX_PATH];
    if (!strcmp(cfg.work_root, cfg.proof_dirs[ii])) strcpy(raw_inc, ".");
    else tmt_normalize_display_path(cfg.work_root, cfg.proof_dirs[ii], raw_inc, sizeof(raw_inc));
    size_t ilen = strlen(raw_inc);
    char hdr[32];
    int hl = snprintf(hdr, sizeof(hdr), ":I[%zu]:", ilen);
    if (hl > 0) ph = tmt_fnv1a64_update(ph, hdr, (size_t)hl);
    ph = tmt_fnv1a64_update(ph, raw_inc, ilen);
    ph = tmt_fnv1a64_update(ph, "\0", 1);
  }
  for (uint32_t ei = 0; ei < cfg.checkpoint_env_count; ei++) {
    const char *ekey = cfg.checkpoint_envs[ei];
    const char *eval = getenv(ekey);
    char ehdr[64];
    int ehl = snprintf(ehdr, sizeof(ehdr), ":env[%zu]:", strlen(ekey));
    if (ehl > 0) ph = tmt_fnv1a64_update(ph, ehdr, (size_t)ehl);
    ph = tmt_fnv1a64_update(ph, ekey, strlen(ekey));
    if (eval) {
      char vhdr[64];
      int vhl = snprintf(vhdr, sizeof(vhdr), "=1[%zu]:", strlen(eval));
      if (vhl > 0) ph = tmt_fnv1a64_update(ph, vhdr, (size_t)vhl);
      ph = tmt_fnv1a64_update(ph, eval, strlen(eval));
      ph = tmt_fnv1a64_update(ph, "\0", 1);
    } else {
      ph = tmt_fnv1a64_update(ph, "=0\0", 3);
    }
  }
  char proof_ctx_hex[32];
  snprintf(proof_ctx_hex, sizeof(proof_ctx_hex), "%016llx", (unsigned long long)ph);

  uint64_t ch = ph;
  if (cfg.c_file[0]) {
    size_t clen = 0;
    char *cbytes = tmt_read_file(cfg.c_file, &clen);
    if (cbytes) {
      ch = tmt_fnv1a64_update(ch, cbytes, clen);
      free(cbytes);
    }
  }
  ch = tmt_fnv1a64_update(ch, cfg.test_cmd, strlen(cfg.test_cmd));
  ch = tmt_fnv1a64_update(ch, cfg.c_file, strlen(cfg.c_file));
  ch = tmt_fnv1a64_update(ch, cfg.c_test_cmd, strlen(cfg.c_test_cmd));
  if (!cfg.proof_only && (cfg.test_cmd[0] || cfg.c_test_cmd[0])) {
    ch = tmt_hash_workspace_test_inputs(ch, cfg.work_root,
                                        cfg.checkpoint_path, cfg.baseline_out, cfg.baseline_in);
  }
  if (!cfg.proof_only && cfg.test_cmd[0]) {
    const char *mode = tmt_test_uses_mutant_file(&cfg) ? "mutant-file" : "isolated";
    ch = tmt_fnv1a64_update(ch, mode, strlen(mode) + 1);
    if (cfg.sanity_check_test_cmd) ch = tmt_fnv1a64_update(ch, ":sanity=1", 9);
  }
  char cfg_bits[64];
  int cbl = snprintf(cfg_bits, sizeof(cfg_bits), "v5:%d:%d",
                     cfg.proof_only ? 1 : 0, cfg.timeout_explicit ? 1 : 0);
  if (cbl > 0) ch = tmt_fnv1a64_update(ch, cfg_bits, (size_t)cbl);
  if (cfg.test_timeout_as_killed) {
    ch = tmt_fnv1a64_update(ch, ":t2k=1", 6);
  }
  char ctx_hex[32];
  snprintf(ctx_hex, sizeof(ctx_hex), "%016llx", (unsigned long long)ch);

  /* Only an absent checkpoint is new. The loader rejects a directory, a dangling link, a FIFO,
     or a path that cannot be examined. */
  struct stat checkpoint_st;
  const bool checkpoint_exists = cfg.checkpoint_path[0] &&
                                 !TMT_PATH_ABSENT(cfg.checkpoint_path, checkpoint_st);
  if (cfg.report_only) {
    if (!cfg.checkpoint_path[0]) {
      fprintf(stderr, "error: --report-only requires --checkpoint FILE\n");
      free(prior_killed.heads); free(prior_killed.rows.items);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
    if (!checkpoint_exists) {
      fprintf(stderr, "error: checkpoint file '%s' does not exist for --report-only\n", cfg.checkpoint_path);
      free(prior_killed.heads); free(prior_killed.rows.items);
      for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
      free(files); free(loaded); free(mutants); free(mutant_file_idx);
      return 1;
    }
  }

  tmt_result_index checkpoint_done = {0};
  size_t checkpoint_mismatched = 0, checkpoint_damaged = 0;
  bool checkpoint_read_failed = false, checkpoint_write_failed = false;
  bool reuse_proof_only = !cfg.report_only && cfg.retest && !cfg.proof_only && (cfg.test_cmd[0] || cfg.c_test_cmd[0]);
  if (checkpoint_exists) {
    if (!tmt_checkpoint_load_ex(cfg.checkpoint_path, ctx_hex, proof_ctx_hex, reuse_proof_only,
                                &checkpoint_done.rows, &checkpoint_mismatched, &checkpoint_damaged, NULL)) {
      fprintf(stderr, "error: failed to read checkpoint '%s'\n", cfg.checkpoint_path);
      checkpoint_read_failed = true;
    }
    if (checkpoint_damaged > 0 && !cfg.quiet) {
      fprintf(stderr, "warning: ignored %zu damaged record(s) in checkpoint '%s'\n",
              checkpoint_damaged, cfg.checkpoint_path);
    }
    if (checkpoint_mismatched > 0) {
      if (cfg.checkpoint_reset_on_mismatch && !cfg.report_only && !checkpoint_read_failed) {
        if (!tmt_check_executable_available(cfg.fstar_exe, NULL, err, sizeof(err))) {
          fprintf(stderr, "error: %s\n", err);
          return 1;
        }
        if (!cfg.quiet) {
          fprintf(stderr, "warning: checkpoint '%s' had %zu stale entries from a different context; resetting\n",
                  cfg.checkpoint_path, checkpoint_mismatched);
        }
        if (!tmt_checkpoint_reset_stale(cfg.checkpoint_path, ctx_hex, &cfg)) {
          fprintf(stderr, "error: failed to reset checkpoint '%s'\n", cfg.checkpoint_path);
          checkpoint_write_failed = true;
        }
      } else if (!cfg.quiet) {
        fprintf(stderr, "warning: skipped %zu checkpoint entries from a different context "
                        "(use --checkpoint-reset-on-mismatch to reset)\n",
                checkpoint_mismatched);
      }
    }
  }

  /* Prepending in file order keeps the last valid record for each ID first. */
  if (checkpoint_done.rows.count) {
    tmt_result_list *rows = &checkpoint_done.rows;
    checkpoint_done.heads = calloc(rows->capacity, sizeof(size_t));
    if (!checkpoint_done.heads) {
      fprintf(stderr, "error: out of memory indexing checkpoint\n");
      return 1;
    }
    for (size_t i = 0; i < rows->count; i++) {
      const char *id = rows->items[i].mutant.finding_id;
      size_t bucket = tmt_fnv1a64(id, strlen(id)) % rows->capacity;
      rows->items[i].next_match = checkpoint_done.heads[bucket];
      checkpoint_done.heads[bucket] = i + 1;
    }
  }

  size_t remaining_proof_trials = 0;
  size_t remaining_layer2_trials = 0;
  uint32_t layer2_sample_file = 0;
  size_t remaining_l2_only_trials = 0;
  size_t planned_ignored = 0;
  size_t planned_prior_skip = 0;
  size_t planned_checkpoint_reuse = 0;
  size_t planned_sampled_prior = 0;
  uint32_t *planned_proof_per_file = NULL;
  if (!cfg.report_only) {
    if (!cfg.quiet && file_count > 0) {
      planned_proof_per_file = (uint32_t *)calloc(file_count, sizeof(uint32_t));
    }
    for (size_t i = 0; i < mutant_count; i++) {
      if (mutants[i].cand.ignored && !cfg.audit_ignores) {
        planned_ignored++;
        continue;
      }
      if (sampled_prior[i]) {
        planned_sampled_prior++;
        remaining_proof_trials++;
        if (remaining_layer2_trials == 0) layer2_sample_file = mutant_file_idx[i];
        remaining_layer2_trials++;
        if (planned_proof_per_file && mutant_file_idx[i] < file_count) {
          planned_proof_per_file[mutant_file_idx[i]]++;
        }
        continue;
      }
      if (!mutants[i].cand.ignored &&
          find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash) != NULL) {
        planned_prior_skip++;
        continue;
      }
      const tmt_trial_result *prev = find_checkpoint_result(&checkpoint_done, mutants[i].finding_id);
      if (!prev) {
        remaining_proof_trials++;
        if (remaining_layer2_trials == 0) layer2_sample_file = mutant_file_idx[i];
        remaining_layer2_trials++;
        if (planned_proof_per_file && mutant_file_idx[i] < file_count) {
          planned_proof_per_file[mutant_file_idx[i]]++;
        }
      } else if (needs_retest_layer2(&cfg, prev)) {
        if (remaining_layer2_trials == 0) layer2_sample_file = mutant_file_idx[i];
        remaining_layer2_trials++;
        remaining_l2_only_trials++;
      } else {
        planned_checkpoint_reuse++;
      }
    }
  }

  char scratch_dir[TMT_MAX_PATH] = "";
  tmt_wt_snapshot wt_snap;
  memset(&wt_snap, 0, sizeof(wt_snap));
  if (!cfg.report_only) {
    if (!make_scratch_dir(scratch_dir, sizeof(scratch_dir))) {
      fprintf(stderr, "error: failed to create temporary scratch directory\n");
      free(planned_proof_per_file);
      return 1;
    }
#ifndef _WIN32
    install_interrupt_handlers();
#endif
    if (remaining_proof_trials > 0 || remaining_layer2_trials > 0) {
      cfg.scratch_dir = scratch_dir;
      tmt_wt_snapshot_capture(&wt_snap, &cfg, scratch_dir);
    }
  }

  tmt_dep_graph dep_graph = {0};
  tmt_baseline_timing *base_timings = (tmt_baseline_timing *)calloc(TMT_MAX_FILES + 2, sizeof(tmt_baseline_timing));
  size_t base_timing_count = 0;
  char baseline_cache[TMT_MAX_PATH] = "";
  double max_base_sec = 0.0;
  bool has_fstar_baseline = false;
  bool has_l2_baseline = false;
  double l2_base_sec = 0.0;
  bool baseline_interrupted = false;
  const char *failed_stage = NULL;
  bool baseline_read_failed = false;
  if (remaining_proof_trials > 0) {
    if (!tmt_check_executable_available(cfg.fstar_exe, NULL, err, sizeof(err))) {
      failed_stage = "fstar";
      goto failed_run;
    }

    if (cfg.cache_dir[0]) {
      bool is_dir = tmt_dir_exists(cfg.cache_dir);
      if (!is_dir || !tmt_fstar_cache_available(cfg.cache_dir)) {
        if (is_dir) {
          snprintf(err, sizeof(err), "No readable, non-empty .checked file found. Rerun without --cache-dir to build the F* baseline or provide a prebuilt cache. Directory: %s", cfg.cache_dir);
        } else {
          snprintf(err, sizeof(err), "--cache-dir '%s' does not exist or is not a directory", cfg.cache_dir);
        }
        failed_stage = "fstar";
        goto failed_run;
      }
      if (!cfg.quiet) {
        fprintf(stderr, "Reusing F* cache '%s', skipping F* baseline verification%s. ",
                cfg.cache_dir, cfg.check_dependents ? " for targets" : ", timing and timeout auto-scaling");
        if (cfg.timeout_sec) fprintf(stderr, "F* per-trial timeout: %us\n", cfg.timeout_sec);
        else fprintf(stderr, "F* per-trial timeout: disabled\n");
      }
#ifdef _WIN32
      if (!_fullpath(baseline_cache, cfg.cache_dir, sizeof(baseline_cache))) {
        snprintf(baseline_cache, sizeof(baseline_cache), "%s", cfg.cache_dir);
      }
#else
      char abs_cache[PATH_MAX];
      if (realpath(cfg.cache_dir, abs_cache)) {
        snprintf(baseline_cache, sizeof(baseline_cache), "%s", abs_cache);
      } else {
        snprintf(baseline_cache, sizeof(baseline_cache), "%s", cfg.cache_dir);
      }
#endif
    } else {
      snprintf(baseline_cache, sizeof(baseline_cache), "%s/baseline-cache", scratch_dir);
      if (!cfg.quiet) fprintf(stderr, "Building baseline F* cache for %u file(s)...\n", file_count);
      int base_abnormal_kind = 0;
      if (!tmt_fstar_build_baseline_cache(&cfg, files, file_count, input_index, baseline_cache,
                                          &max_base_sec, NULL, NULL,
                                          base_timings, TMT_MAX_FILES, &base_timing_count,
                                          &base_abnormal_kind,
                                          err, sizeof(err))) {
#ifndef _WIN32
        if (g_tmt_interrupted != 0) {
          baseline_interrupted = true;
        } else
#endif
        {
          if (base_abnormal_kind != 0) {
            tmt_run_after_abnormal_exit(&cfg, "baseline",
                                        base_abnormal_kind == 1 ? "timeout" : "signal");
          }
          failed_stage = "fstar";
          goto failed_run;
        }
      }
      if (!baseline_interrupted) {
        has_fstar_baseline = true;
      }
    }

    uint32_t initial_timeout = cfg.timeout_sec;
    if (!baseline_interrupted && cfg.check_dependents) {
      /* The default downstream baseline budget is six times the target trial budget. */
      uint32_t target_timeout = (uint32_t)(max_base_sec * 2.0 + 10.0);
      if (!cfg.timeout_explicit && target_timeout > cfg.timeout_sec) cfg.timeout_sec = target_timeout;
      int dep_abnormal_kind = 0;
      if (!tmt_fstar_build_dep_graph(&cfg, files, file_count, &dep_graph, &dep_abnormal_kind, err, sizeof(err))) {
#ifndef _WIN32
        if (g_tmt_interrupted != 0) {
          baseline_interrupted = true;
        } else
#endif
        {
          if (dep_abnormal_kind != 0) {
            tmt_run_after_abnormal_exit(&cfg, "baseline-dep-graph",
                                        dep_abnormal_kind == 1 ? "timeout" : "signal");
          }
          failed_stage = "dep-graph";
          goto failed_run;
        }
      }
      uint32_t max_rev = 0, files_with_deps = 0;
      if (!baseline_interrupted) {
        for (uint32_t fi = 0; fi < file_count; fi++) {
          uint32_t count = tmt_fstar_count_reverse_dependents(&dep_graph, files[fi]);
          if (count == UINT32_MAX) {
            snprintf(err, sizeof(err), "F* dependency graph missing target '%s' for --check-dependents", files[fi]);
            failed_stage = "dep-graph";
            goto failed_run;
          }
          if (count > 0) files_with_deps++;
          if (count > max_rev) max_rev = count;
        }
        /* Never write downstream .checked files into a caller-owned cache. */
        char downstream_cache[TMT_MAX_PATH];
        snprintf(downstream_cache, sizeof(downstream_cache), "%s/dependent-cache", scratch_dir);
        if (!tmt_fstar_build_baseline_cache(&cfg, files, file_count, NULL, downstream_cache,
                                            &max_base_sec, &dep_graph, baseline_cache, base_timings, TMT_MAX_FILES,
                                            &base_timing_count, &dep_abnormal_kind, err, sizeof(err))) {
#ifndef _WIN32
          if (g_tmt_interrupted != 0) {
            baseline_interrupted = true;
          } else
#endif
          {
            if (dep_abnormal_kind) {
              tmt_run_after_abnormal_exit(&cfg, "baseline-dependents",
                                          dep_abnormal_kind == 1 ? "timeout" : "signal");
            }
            failed_stage = "fstar";
            goto failed_run;
          }
        }
      }
      if (!baseline_interrupted && !cfg.quiet) {
        fprintf(stderr,
                "Dependents scope (--check-dependents): %u/%u target file(s) have reverse dependents "
                "(max %u downstream module(s); baseline %.1fs/module)\n",
                files_with_deps, file_count, max_rev, max_base_sec);
      }
    }
    /* Include downstream timings even when the target cache was supplied. */
    if (!baseline_interrupted && max_base_sec > 0.0) {
      uint32_t recommended = (uint32_t)(max_base_sec * 2.0 + 10.0);
      if (!cfg.timeout_explicit && recommended > initial_timeout) {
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
  }

#ifndef _WIN32
  if (g_tmt_interrupted != 0) baseline_interrupted = true;
#endif
  if (!baseline_interrupted && remaining_layer2_trials > 0 && !cfg.proof_only && cfg.test_cmd[0]) {
    if (!cfg.quiet) fprintf(stderr, "Layer 2 --test-cmd mode: %s%s\n",
                            tmt_test_uses_mutant_file(&cfg) ? "mutant-file" : "isolated",
                            cfg.test_mode == TMT_TEST_AUTO ? " (auto)" : "");
    tmt_baseline_timing l2_timing;
    int l2_abnormal_kind = 0;
    if (!tmt_c_check_baseline_test_cmd(&cfg, loaded[layer2_sample_file].path,
                                       loaded[layer2_sample_file].bytes, loaded[layer2_sample_file].len,
                                       scratch_dir, &l2_timing, &l2_abnormal_kind, err, sizeof(err))) {
#ifndef _WIN32
      if (g_tmt_interrupted != 0) {
        baseline_interrupted = true;
      } else
#endif
      {
        if (base_timings && base_timing_count < TMT_MAX_FILES + 2 && l2_timing.file[0]) {
          base_timings[base_timing_count++] = l2_timing;
        }
        if (l2_abnormal_kind == 1 || l2_abnormal_kind == 2) {
          tmt_run_after_abnormal_exit(&cfg, "baseline-test-cmd",
                                      l2_abnormal_kind == 1 ? "timeout" : "signal");
        }
        if (l2_abnormal_kind != 0) {
          tmt_run_after_failed_trial(&cfg, "baseline-test-cmd",
                                     l2_abnormal_kind == 1 ? "timeout" :
                                     (l2_abnormal_kind == 2 ? "signal" : "failed"));
        }
        failed_stage = "test-cmd";
        goto failed_run;
      }
    }
    if (base_timings && base_timing_count < TMT_MAX_FILES + 2 && l2_timing.file[0]) {
      base_timings[base_timing_count++] = l2_timing;
    }
    if (!baseline_interrupted) {
      has_l2_baseline = true;
      l2_base_sec = l2_timing.duration_ms / 1000.0;
    }
  }
  double total_proof_work_sec = 0.0;
  double max_proof_trial_sec = 0.0;
  if (!cfg.quiet && !cfg.report_only && !baseline_interrupted &&
      has_fstar_baseline && remaining_proof_trials > 0) {
    if (planned_proof_per_file) {
      for (uint32_t fi = 0; fi < file_count; fi++) {
        uint32_t cnt = planned_proof_per_file[fi];
        if (cnt == 0) continue;
        char canonical[TMT_MAX_PATH];
        tmt_normalize_display_path(cfg.work_root, loaded[fi].path, canonical, sizeof(canonical));
        double file_sec = max_base_sec;
        for (size_t bi = 0; bi < base_timing_count; bi++) {
          if (strcmp(base_timings[bi].file, canonical) == 0 &&
              strcmp(base_timings[bi].status, "ok") == 0) {
            file_sec = base_timings[bi].duration_ms / 1000.0;
            break;
          }
        }
        if (file_sec > 0.0) {
          total_proof_work_sec += (double)cnt * file_sec;
          if (file_sec > max_proof_trial_sec) max_proof_trial_sec = file_sec;
        }
      }
    } else {
      total_proof_work_sec = (double)remaining_proof_trials * (max_base_sec > 0.0 ? max_base_sec : 0.0);
      max_proof_trial_sec = max_base_sec > 0.0 ? max_base_sec : 0.0;
    }
  }
  free(planned_proof_per_file);
  planned_proof_per_file = NULL;
  free(base_timings);
  base_timings = NULL;

  tmt_report_meta report_meta;
  memset(&report_meta, 0, sizeof(report_meta));
  report_meta.check_dependents = cfg.check_dependents;
  report_meta.audit_ignores = cfg.audit_ignores;
  report_meta.has_prior_reports = (cfg.skip_killed_from_count > 0);
  report_meta.has_checkpoint = (cfg.checkpoint_path[0] != '\0');
  if (cfg.report_only) {
    report_meta.baseline_skipped = true;
    snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "report-only");
  } else if (mutant_count == 0) {
    report_meta.baseline_skipped = true;
    snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "no-candidates");
  } else if (remaining_proof_trials == 0 && remaining_layer2_trials == 0) {
    report_meta.baseline_skipped = true;
    if (planned_checkpoint_reuse > 0 && planned_prior_skip > 0) {
      snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "checkpoint+prior-report");
    } else if (planned_checkpoint_reuse > 0) {
      snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "checkpoint");
    } else if (planned_prior_skip > 0) {
      snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "prior-report");
    } else if (planned_ignored > 0) {
      snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "ignored");
    } else {
      snprintf(report_meta.baseline_skip_reason, sizeof(report_meta.baseline_skip_reason), "cached");
    }
  }

  tmt_trace_entry *trace_entries = (tmt_trace_entry *)calloc(4096, sizeof(tmt_trace_entry));
  size_t trace_count = 0;
  if (!baseline_interrupted && trace_entries && remaining_layer2_trials > 0 && !cfg.proof_only &&
      cfg.c_file[0] && cfg.c_test_cmd[0]) {
    if (!cfg.quiet) fprintf(stderr, "Running Layer 2 C operand trace baseline...\n");
    trace_count = tmt_c_run_trace_baseline(&cfg, scratch_dir, trace_entries, 4096,
                                           &report_meta.trace_baseline_failed,
                                           report_meta.trace_warning, sizeof(report_meta.trace_warning));
#ifndef _WIN32
    if (g_tmt_interrupted != 0) {
      baseline_interrupted = true;
      report_meta.trace_baseline_failed = false;
      report_meta.trace_warning[0] = '\0';
      trace_count = 0;
    } else
#endif
    if (report_meta.trace_baseline_failed && report_meta.trace_warning[0]) {
      fprintf(stderr, "warning: %s\n", report_meta.trace_warning);
    }
  }

  tmt_baseline_entry *baseline_entries = (tmt_baseline_entry *)calloc(4096, sizeof(tmt_baseline_entry));
  size_t baseline_count = 0;
  /* As with the checkpoint, only an absent file is new. Opening a FIFO would block. */
  struct stat baseline_st;
  if (cfg.baseline_in[0] && !TMT_PATH_ABSENT(cfg.baseline_in, baseline_st)) {
    if (!baseline_entries || !tmt_file_exists(cfg.baseline_in) ||
        !tmt_baseline_load(cfg.baseline_in, baseline_entries, &baseline_count, 4096)) {
      snprintf(err, sizeof(err), "failed to load baseline file '%.400s' (not a regular file, unreadable, or exceeded 4096 entries)",
               cfg.baseline_in);
      baseline_read_failed = true;
      tmt_baseline_free(baseline_entries, baseline_count);
      free(baseline_entries);
      free(trace_entries);
      goto failed_run;
    }
  }

  tmt_result_list results = {0};
  results.items = (tmt_trial_result *)calloc(mutant_count ? mutant_count : 1, sizeof(tmt_trial_result));
  if (!results.items) {
    fprintf(stderr, "error: out of memory allocating results\n");
    tmt_baseline_free(baseline_entries, baseline_count);
    free(baseline_entries);
    free(trace_entries);
    goto failed_run;
  }
  results.count = mutant_count;
  results.capacity = mutant_count;
  for (size_t i = 0; i < mutant_count; i++) {
    results.items[i].mutant = mutants[i];
    results.items[i].unevaluated = true;
  }

  uint32_t workers = cfg.concurrency > 0 ? cfg.concurrency : 1;
  if (workers > mutant_count) workers = mutant_count > 0 ? (uint32_t)mutant_count : 1;
  if (workers > 1 && cfg.after_failed_trial[0] && !cfg.proof_only && cfg.test_cmd[0]) {
    workers = 1;
    if (!cfg.quiet) {
      fprintf(stderr, "note: --after-failed-trial serializes execution to 1 worker to prevent reset hooks from racing with concurrent trials\n");
    }
  }
  bool any_infra_error = false;
  size_t evaluated_count = 0;
  int interrupted_sig = 0;

  bool allow_checkpoint_write = !report_meta.trace_baseline_failed;

  if (baseline_interrupted) {
#ifndef _WIN32
    interrupted_sig = (int)g_tmt_interrupted;
#endif
    resolve_remaining_on_interrupt(&cfg, mutants, sampled_prior, 0, mutant_count,
                                   &prior_killed, &checkpoint_done,
                                   baseline_entries, baseline_count,
                                   &results, &evaluated_count, &report_meta);
  } else if (cfg.report_only) {
    for (size_t i = 0; i < mutant_count; i++) {
      bool is_sampled = sampled_prior[i];
      const tmt_trial_result *pk = (!mutants[i].cand.ignored && !is_sampled)
        ? find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash)
        : NULL;
      const tmt_trial_result *prev = pk ? NULL : find_checkpoint_result(&checkpoint_done, mutants[i].finding_id);
      if (mutants[i].cand.ignored && !cfg.audit_ignores) {
        memset(&results.items[i], 0, sizeof(results.items[i]));
        results.items[i].mutant = mutants[i];
        results.items[i].verdict = 8;
        evaluated_count++;
      } else if (pk) {
        results.items[i] = *pk;
        results.items[i].mutant = mutants[i];
        results.items[i].unevaluated = false;
        results.items[i].skipped_from_prior = true;
        evaluated_count++;
      } else if (prev) {
        results.items[i] = *prev;
        results.items[i].mutant = mutants[i];
        results.items[i].unevaluated = false;
        report_meta.checkpoint_reused++;
        evaluated_count++;
      } else {
        results.items[i].mutant = mutants[i];
        results.items[i].unevaluated = true;
        report_meta.unevaluated_count++;
        report_meta.incomplete = true;
      }
      apply_baseline_guard(baseline_entries, baseline_count, &results.items[i],
                           &report_meta.baseline_mismatched, cfg.quiet);
    }
  } else {
    size_t planned_to_run = remaining_proof_trials + remaining_l2_only_trials;
    size_t attempts = 0;
    if (!cfg.quiet) {
      double min_est_sec = 0.0, max_est_sec = 0.0;
      bool has_eta = tmt_estimate_initial_eta_range(
        remaining_proof_trials, remaining_l2_only_trials,
        total_proof_work_sec, max_proof_trial_sec, has_fstar_baseline,
        l2_base_sec, has_l2_baseline,
        workers, &min_est_sec, &max_est_sec);
      char eta_buf[96] = "";
      if (has_eta) {
        tmt_format_eta_label(min_est_sec, max_est_sec, eta_buf, sizeof(eta_buf));
      }
      if (planned_prior_skip > 0 || planned_checkpoint_reuse > 0 ||
          planned_sampled_prior > 0 || planned_ignored > 0) {
        fprintf(stderr, "Evaluating %zu mutant(s) (%zu to run", mutant_count, planned_to_run);
        if (planned_prior_skip > 0) fprintf(stderr, ", %zu prior-report", planned_prior_skip);
        if (planned_sampled_prior > 0) fprintf(stderr, ", %zu sampled-prior", planned_sampled_prior);
        if (planned_checkpoint_reuse > 0) fprintf(stderr, ", %zu checkpoint", planned_checkpoint_reuse);
        if (planned_ignored > 0) fprintf(stderr, ", %zu ignored", planned_ignored);
        if (report_meta.baseline_skipped) {
          fprintf(stderr, "; baseline skipped: %s", report_meta.baseline_skip_reason);
        }
        if (has_eta) {
          fprintf(stderr, ") with %u worker(s) (est. %s)...\n", workers, eta_buf);
        } else {
          fprintf(stderr, ") with %u worker(s)...\n", workers);
        }
      } else {
        if (has_eta) {
          fprintf(stderr, "Evaluating %zu mutant(s) with %u worker(s) (est. %s)...\n",
                  mutant_count, workers, eta_buf);
        } else {
          fprintf(stderr, "Evaluating %zu mutant(s) with %u worker(s)...\n", mutant_count, workers);
        }
      }
    }
    double eval_start_ms = tmt_now_ms();

    if (workers <= 1) {
      char wdir[TMT_MAX_PATH];
      snprintf(wdir, sizeof(wdir), "%s/worker-0", scratch_dir);
      for (size_t i = 0; i < mutant_count; i++) {
#ifndef _WIN32
        if (g_tmt_interrupted != 0) {
          interrupted_sig = (int)g_tmt_interrupted;
          resolve_remaining_on_interrupt(&cfg, mutants, sampled_prior, i, mutant_count,
                                         &prior_killed, &checkpoint_done,
                                         baseline_entries, baseline_count,
                                         &results, &evaluated_count, &report_meta);
          break;
        }
#endif
        bool is_sampled = sampled_prior[i];
        const tmt_trial_result *pk = (!mutants[i].cand.ignored && !is_sampled)
          ? find_prior_killed_result(&prior_killed, mutants[i].finding_id, mutants[i].file_hash)
          : NULL;
        const tmt_trial_result *prev = (pk || is_sampled) ? NULL : find_checkpoint_result(&checkpoint_done, mutants[i].finding_id);
        bool retest_l2 = (pk || is_sampled) ? false : needs_retest_layer2(&cfg, prev);
        if (pk) {
          results.items[i] = *pk;
          results.items[i].mutant = mutants[i];
          results.items[i].skipped_from_prior = true;
        } else if (prev && !retest_l2) {
          results.items[i] = *prev;
          results.items[i].mutant = mutants[i];
          report_meta.checkpoint_reused++;
        } else {
          uint32_t fi = mutant_file_idx[i];
          run_single_trial(&cfg, &mutants[i], loaded[fi].bytes, loaded[fi].len,
                           baseline_cache, wdir, &dep_graph, trace_entries, trace_count,
                           retest_l2, &results.items[i]);
          if (is_sampled) {
            annotate_sampled_prior(&prior_killed, &results.items[i], &report_meta.sampled_prior_disagreed);
            report_meta.sampled_prior_killed++;
          }
#ifndef _WIN32
          if (g_tmt_interrupted != 0) {
            interrupted_sig = (int)g_tmt_interrupted;
            bool was_disagreed = results.items[i].prior_disagreed;
            memset(&results.items[i], 0, sizeof(results.items[i]));
            results.items[i].mutant = mutants[i];
            results.items[i].unevaluated = true;
            report_meta.unevaluated_count++;
            if (is_sampled && report_meta.sampled_prior_killed > 0) report_meta.sampled_prior_killed--;
            if (was_disagreed && report_meta.sampled_prior_disagreed > 0) report_meta.sampled_prior_disagreed--;
            resolve_remaining_on_interrupt(&cfg, mutants, sampled_prior, i + 1, mutant_count,
                                           &prior_killed, &checkpoint_done,
                                           baseline_entries, baseline_count,
                                           &results, &evaluated_count, &report_meta);
            break;
          }
#endif
          if (results.items[i].infra_error) {
            any_infra_error = true;
            fprintf(stderr, "\nerror: infrastructure failure on %s (%s:%u): %s\n",
                    mutants[i].finding_id, mutants[i].file, mutants[i].cand.edit.line,
                    results.items[i].detail[0] ? results.items[i].detail : "unknown error");
          } else if (allow_checkpoint_write && cfg.checkpoint_path[0]) {
            if (!tmt_checkpoint_append_ex(cfg.checkpoint_path, ctx_hex, proof_ctx_hex, &results.items[i], &cfg)) {
              if (!checkpoint_write_failed) {
                fprintf(stderr, "\nerror: failed to write checkpoint '%s'\n", cfg.checkpoint_path);
              }
              checkpoint_write_failed = true;
            }
          }
        }
        evaluated_count++;
        apply_baseline_guard(baseline_entries, baseline_count, &results.items[i],
                             &report_meta.baseline_mismatched, cfg.quiet);
        if (!cfg.quiet) {
          if (!pk && (!prev || retest_l2) && (!mutants[i].cand.ignored || cfg.audit_ignores)) attempts++;
          emit_progress(i + 1, mutant_count, attempts, planned_to_run, tmt_verdict_name(results.items[i].verdict), eval_start_ms);
        }
      }
      if (!cfg.quiet && mutant_count > 0) fprintf(stderr, "\n");
    } else {
#ifdef _WIN32
      win_pool_ctx pool;
      memset(&pool, 0, sizeof(pool));
      pool.config = cfg_ptr;
      pool.mutants = mutants;
      pool.mutant_file_idx = mutant_file_idx;
      pool.loaded = loaded;
      pool.baseline_cache = baseline_cache;
      pool.scratch_dir = scratch_dir;
      pool.dep_graph = &dep_graph;
      pool.trace_entries = trace_entries;
      pool.trace_count = trace_count;
      pool.checkpoint_done = &checkpoint_done;
      pool.prior_killed = &prior_killed;
      pool.sampled_prior = sampled_prior;
      pool.ctx_hex = ctx_hex;
      pool.proof_ctx_hex = proof_ctx_hex;
      pool.allow_checkpoint_write = allow_checkpoint_write;
      pool.baseline_entries = baseline_entries;
      pool.baseline_count = baseline_count;
      pool.results = &results;
      pool.mutant_count = mutant_count;
      pool.planned = planned_to_run;
      pool.start_ms = eval_start_ms;
      InitializeCriticalSection(&pool.lock);

      HANDLE *threads = (HANDLE *)calloc(workers, sizeof(HANDLE));
      win_worker_arg *wargs = (win_worker_arg *)calloc(workers, sizeof(win_worker_arg));
      if (threads && wargs) {
        for (uint32_t w = 0; w < workers; w++) {
          wargs[w].pool = &pool;
          wargs[w].worker_id = w;
          threads[w] = CreateThread(NULL, 0, win_worker_main, &wargs[w], 0, NULL);
        }
        for (uint32_t w = 0; w < workers; w++) {
          if (threads[w]) {
            WaitForSingleObject(threads[w], INFINITE);
            CloseHandle(threads[w]);
          }
        }
      } else {
        pool.any_infra_error = true;
      }
      DeleteCriticalSection(&pool.lock);
      free(threads);
      free(wargs);
      any_infra_error = pool.any_infra_error;
      if (pool.checkpoint_write_failed) checkpoint_write_failed = true;
      evaluated_count = pool.evaluated_count;
      report_meta.checkpoint_reused += pool.checkpoint_reused;
      report_meta.sampled_prior_killed += pool.sampled_prior_killed;
      report_meta.sampled_prior_disagreed += pool.sampled_prior_disagreed;
      report_meta.baseline_mismatched += pool.baseline_mismatched;
      if (!cfg.quiet && mutant_count > 0) fprintf(stderr, "\n");
#else
      typedef struct {
        pid_t pid;
        int pipe_fd;
        size_t mutant_idx;
        char wdir[TMT_MAX_PATH];
        bool active, unusable;
      } worker_slot;

      worker_slot *slots = (worker_slot *)calloc(workers, sizeof(worker_slot));
      size_t group_bytes = workers * sizeof(_Atomic int);
      _Atomic int *groups = mmap(NULL, group_bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
#ifdef __linux__
      bool can_reap = prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0;
#else
      bool can_reap = true;
#endif
      if (!slots || groups == MAP_FAILED || !can_reap) {
        if (groups != MAP_FAILED) munmap(groups, group_bytes);
        free(slots);
        any_infra_error = true;
      } else {
        for (uint32_t w = 0; w < workers; w++) atomic_init(&groups[w], 0);
        size_t next_idx = 0, completed = 0;
        uint32_t active_workers = 0;

        while (completed < mutant_count && g_tmt_interrupted == 0) {
          for (uint32_t w = 0; w < workers && next_idx < mutant_count && g_tmt_interrupted == 0; w++) {
            if (slots[w].active || slots[w].unusable) continue;
            size_t idx = next_idx;
            bool is_sampled = sampled_prior[idx];
            const tmt_trial_result *pk = (!mutants[idx].cand.ignored && !is_sampled)
              ? find_prior_killed_result(&prior_killed, mutants[idx].finding_id, mutants[idx].file_hash)
              : NULL;
            if (pk) {
              next_idx++;
              results.items[idx] = *pk;
              results.items[idx].mutant = mutants[idx];
              results.items[idx].skipped_from_prior = true;
              apply_baseline_guard(baseline_entries, baseline_count, &results.items[idx],
                                   &report_meta.baseline_mismatched, cfg.quiet);
              completed++;
              evaluated_count++;
              w--;
              continue;
            }
            const tmt_trial_result *prev = is_sampled ? NULL : find_checkpoint_result(&checkpoint_done, mutants[idx].finding_id);
            bool retest_l2 = is_sampled ? false : needs_retest_layer2(&cfg, prev);
            if (prev && !retest_l2) {
              next_idx++;
              results.items[idx] = *prev;
              results.items[idx].mutant = mutants[idx];
              report_meta.checkpoint_reused++;
              apply_baseline_guard(baseline_entries, baseline_count, &results.items[idx],
                                   &report_meta.baseline_mismatched, cfg.quiet);
              completed++;
              evaluated_count++;
              w--;
              continue;
            }
            int pfd[2];
            if (pipe(pfd) != 0) {
              any_infra_error = true;
              break;
            }
            if (fcntl(pfd[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(pfd[1], F_SETFD, FD_CLOEXEC) < 0) {
              close(pfd[0]); close(pfd[1]);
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
              g_tmt_command_group = &groups[w];
              setpgid(0, 0);
              g_tmt_interrupted = 0;
              close(pfd[0]);
              tmt_trial_result tr;
              uint32_t fi = mutant_file_idx[idx];
              run_single_trial(&cfg, &mutants[idx], loaded[fi].bytes, loaded[fi].len,
                               baseline_cache, slots[w].wdir, &dep_graph, trace_entries, trace_count,
                               retest_l2, &tr);
              if (is_sampled) annotate_sampled_prior(&prior_killed, &tr, NULL);
              if (g_tmt_interrupted != 0) {
                close(pfd[1]);
                _exit(128 + (int)g_tmt_interrupted);
              }
              ssize_t wr = write(pfd[1], &tr, sizeof(tr));
              (void)wr;
              close(pfd[1]);
              _exit(0);
            }
            setpgid(pid, pid);
            next_idx++;
            close(pfd[1]);
            slots[w].pid = pid;
            slots[w].pipe_fd = pfd[0];
            slots[w].mutant_idx = idx;
            slots[w].active = true;
            active_workers++;
          }

          if (active_workers == 0) break;

          int status = 0;
          pid_t done_pid = 0;
          while (g_tmt_interrupted == 0) {
            for (uint32_t w = 0; w < workers && !done_pid; w++) {
              if (slots[w].active) done_pid = waitpid(slots[w].pid, &status, WNOHANG);
            }
            if (done_pid != 0) break;
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
          }
          if (done_pid > 0) {
            /* Always retire a reaped worker slot before interrupt cleanup can signal its PGID. */
            for (uint32_t w = 0; w < workers; w++) {
              if (slots[w].active && slots[w].pid == done_pid) {
                if (!retire_command_group(&groups[w])) {
                  any_infra_error = true;
                  slots[w].unusable = true;
                }
                tmt_trial_result tr;
                memset(&tr, 0, sizeof(tr));
                ssize_t rd = WIFEXITED(status) && WEXITSTATUS(status) == 0
                               ? read(slots[w].pipe_fd, &tr, sizeof(tr)) : -1;
                close(slots[w].pipe_fd);
                slots[w].active = false;
                active_workers--;
                size_t idx = slots[w].mutant_idx;
                if (!mutants[idx].cand.ignored || cfg.audit_ignores) attempts++;
                if (rd == (ssize_t)sizeof(tr)) {
                  results.items[idx] = tr;
                  if (tr.sampled_prior_killed) report_meta.sampled_prior_killed++;
                  if (tr.prior_disagreed) report_meta.sampled_prior_disagreed++;
                  if (tr.infra_error) {
                    any_infra_error = true;
                    fprintf(stderr, "\nerror: infrastructure failure on %s (%s:%u): %s\n",
                            mutants[idx].finding_id, mutants[idx].file, mutants[idx].cand.edit.line,
                            tr.detail[0] ? tr.detail : "unknown error");
                  }
                  if (!results.items[idx].infra_error && allow_checkpoint_write && cfg.checkpoint_path[0]) {
                    if (!tmt_checkpoint_append_ex(cfg.checkpoint_path, ctx_hex, proof_ctx_hex, &results.items[idx], &cfg)) {
                      if (!checkpoint_write_failed) {
                        fprintf(stderr, "\nerror: failed to write checkpoint '%s'\n", cfg.checkpoint_path);
                      }
                      checkpoint_write_failed = true;
                    }
                  }
                  apply_baseline_guard(baseline_entries, baseline_count, &results.items[idx],
                                       &report_meta.baseline_mismatched, cfg.quiet);
                  completed++;
                  evaluated_count++;
                  if (!cfg.quiet) {
                    emit_progress(completed, mutant_count, attempts, planned_to_run,
                                  tmt_verdict_name(results.items[idx].verdict), eval_start_ms);
                  }
                } else if (g_tmt_interrupted != 0) {
                  results.items[idx].mutant = mutants[idx];
                  results.items[idx].unevaluated = true;
                  report_meta.unevaluated_count++;
                } else {
                  memset(&results.items[idx], 0, sizeof(results.items[idx]));
                  results.items[idx].mutant = mutants[idx];
                  results.items[idx].verdict = 7;
                  results.items[idx].infra_error = true;
                  if (WIFSIGNALED(status)) {
                    snprintf(results.items[idx].detail, sizeof(results.items[idx].detail),
                             "worker process killed by signal %d", WTERMSIG(status));
                  } else if (WIFEXITED(status)) {
                    snprintf(results.items[idx].detail, sizeof(results.items[idx].detail),
                             "worker process exited unexpectedly with code %d", WEXITSTATUS(status));
                  } else {
                    snprintf(results.items[idx].detail, sizeof(results.items[idx].detail),
                             "worker process terminated abnormally");
                  }
                  any_infra_error = true;
                  fprintf(stderr, "\nerror: infrastructure failure on %s (%s:%u): %s\n",
                          mutants[idx].finding_id, mutants[idx].file, mutants[idx].cand.edit.line,
                          results.items[idx].detail);
                  apply_baseline_guard(baseline_entries, baseline_count, &results.items[idx],
                                       &report_meta.baseline_mismatched, cfg.quiet);
                  completed++;
                  evaluated_count++;
                  if (!cfg.quiet) {
                    emit_progress(completed, mutant_count, attempts, planned_to_run,
                                  tmt_verdict_name(results.items[idx].verdict), eval_start_ms);
                  }
                }
                break;
              }
            }
          }
          if (g_tmt_interrupted != 0) break;
          if (done_pid < 0) {
            if (errno == EINTR) continue;
            any_infra_error = true;
            break;
          }
        }

        if (g_tmt_interrupted != 0) {
          interrupted_sig = (int)g_tmt_interrupted;
          for (uint32_t w = 0; w < workers; w++) {
            if (!slots[w].active) continue;
            int st = 0;
            pid_t wp = waitpid(slots[w].pid, &st, WNOHANG);
            if (wp == slots[w].pid || (wp < 0 && errno != EINTR)) {
              if (!retire_command_group(&groups[w])) any_infra_error = true;
              close(slots[w].pipe_fd);
              size_t idx = slots[w].mutant_idx;
              results.items[idx].mutant = mutants[idx];
              results.items[idx].unevaluated = true;
              report_meta.unevaluated_count++;
              slots[w].active = false;
              active_workers--;
              continue;
            }
            kill(-slots[w].pid, SIGTERM);
          }
          uint32_t wait_grace = (cfg.kill_grace_sec < 2 ? cfg.kill_grace_sec : 2) + 1;
          double grace_end = tmt_now_ms() + (double)wait_grace * 1000.0;
          while (active_workers > 0 && tmt_now_ms() < grace_end) {
            for (uint32_t w = 0; w < workers; w++) {
              if (!slots[w].active) continue;
              int st = 0;
              pid_t wp = waitpid(slots[w].pid, &st, WNOHANG);
              if (wp == slots[w].pid || (wp < 0 && errno != EINTR)) {
                if (!retire_command_group(&groups[w])) any_infra_error = true;
                close(slots[w].pipe_fd);
                size_t idx = slots[w].mutant_idx;
                results.items[idx].mutant = mutants[idx];
                results.items[idx].unevaluated = true;
                report_meta.unevaluated_count++;
                slots[w].active = false;
                active_workers--;
              }
            }
            if (active_workers > 0) {
              struct timespec ts = {0, 10000000};
              nanosleep(&ts, NULL);
            }
          }
          for (uint32_t w = 0; w < workers; w++) {
            if (!slots[w].active) continue;
            kill(-slots[w].pid, SIGKILL);
            int st = 0;
            while (waitpid(slots[w].pid, &st, 0) < 0 && errno == EINTR) {}
            if (!retire_command_group(&groups[w])) any_infra_error = true;
            close(slots[w].pipe_fd);
            size_t idx = slots[w].mutant_idx;
            results.items[idx].mutant = mutants[idx];
            results.items[idx].unevaluated = true;
            report_meta.unevaluated_count++;
            slots[w].active = false;
            active_workers--;
          }
          resolve_remaining_on_interrupt(&cfg, mutants, sampled_prior, next_idx, mutant_count,
                                         &prior_killed, &checkpoint_done,
                                         baseline_entries, baseline_count,
                                         &results, &evaluated_count, &report_meta);
        }
        if (!cfg.quiet && mutant_count > 0) fprintf(stderr, "\n");
        munmap(groups, group_bytes);
        free(slots);
      }
#endif
    }
  }

  bool inputs_changed = false;
  if (monitor_inputs && !cfg.report_only && (remaining_proof_trials || remaining_layer2_trials)) {
    uint64_t final_inputs = tmt_fnv1a64_init();
    inputs_changed = !tmt_hash_proof_inputs(&cfg, &final_inputs, err, sizeof(err)) || final_inputs != proof_inputs;
    if (inputs_changed) {
      fprintf(stderr, "warning: F* inputs changed during analysis; discarding this run's records and skipping baseline publication\n");
      checkpoint_write_failed = true;
    }
  }
  if (cfg.checkpoint_stream) {
    /* Only this writer can append while the descriptor is locked. Roll back
       its suffix on the same inode, including after a graceful interrupt. */
    if (inputs_changed) {
#ifdef _WIN32
      int rc = _chsize_s(_fileno(cfg.checkpoint_stream), cfg.checkpoint_start);
#else
      int rc = ftruncate(fileno(cfg.checkpoint_stream), cfg.checkpoint_start);
#endif
      if (rc) fprintf(stderr, "error: cannot roll back checkpoint '%s'; discard it before resuming\n", cfg.checkpoint_path);
    }
    if (fclose(cfg.checkpoint_stream)) checkpoint_write_failed = true;
    cfg.checkpoint_stream = NULL;
  }
#ifndef _WIN32
  if (!interrupted_sig) interrupted_sig = (int)g_tmt_interrupted;
#endif
  bool baseline_write_failed = false;
  if (interrupted_sig != 0) {
    fprintf(stderr, "warning: interrupted by signal %d; emitting partial report (%zu/%zu evaluated, %zu unevaluated)\n",
            interrupted_sig, evaluated_count, mutant_count, report_meta.unevaluated_count);
  }

  if (cfg.baseline_out[0] && !inputs_changed && interrupted_sig == 0) {
    bool is_filtered_scope = cfg.has_line_scope || cfg.fn_filter_count > 0 ||
                             cfg.since_rev[0] || cfg.shard_total > 0 ||
                             cfg.only_rule_count > 0 || cfg.exclude_rule_count > 0 ||
                             cfg.exclude_pattern_count > 0 || cfg.target_count > 0 ||
                             !cfg.full_mutators || !cfg.include_specs ||
                             mutant_count == 0;
    bool run_incomplete = any_infra_error || report_meta.incomplete ||
                          (!cfg.report_only && evaluated_count != mutant_count);
    bool merge_out_of_scope = (is_filtered_scope && !cfg.replace_baseline) || run_incomplete;
    bool preserve_full_only = !cfg.full_mutators && !cfg.replace_baseline;
    size_t preserved = 0, removed = 0;
    if (!tmt_baseline_save_scoped(cfg.baseline_out, &results, baseline_entries, baseline_count,
                                  merge_out_of_scope, preserve_full_only, &preserved, &removed, &cfg)) {
      fprintf(stderr, "error: failed to write baseline file '%s'\n", cfg.baseline_out);
      baseline_write_failed = true;
    } else if (!cfg.quiet && (preserved > 0 || removed > 0)) {
      fprintf(stderr, "Baseline '%s' updated (preserved %zu out-of-scope, removed %zu)\n",
              cfg.baseline_out, preserved, removed);
    }
  }

  for (size_t i = 0; i < results.count; i++) {
    if (!results.items[i].unevaluated && results.items[i].ignored_killable) {
      const char *by = !results.items[i].proof_passed ? "F* proof"
                                                      : (results.items[i].test_timed_out ? "Layer 2 test timeout" : "Layer 2 test");
      fprintf(stderr, "warning: tmt:ignore at %s:%u hides a killable mutation (%s: %s `%s` -> `%s`, killed by %s)\n",
              results.items[i].mutant.file, results.items[i].mutant.cand.edit.line,
              results.items[i].mutant.finding_id,
              tmt_rule_name(results.items[i].mutant.cand.rule_id),
              results.items[i].mutant.original_text,
              results.items[i].mutant.replacement_text,
              by);
    }
  }

  if (wt_snap.active) {
    tmt_wt_diff_report wt_diff;
    tmt_wt_snapshot_reconcile(&wt_snap, cfg.clean_created, &wt_diff);
    tmt_wt_emit_diagnostics(&wt_diff, cfg.clean_created, cfg.quiet, stderr);
    apply_wt_diff_to_meta(&wt_diff, &report_meta);
  }
#ifndef _WIN32
  if (interrupted_sig == 0 && g_tmt_interrupted != 0) {
    interrupted_sig = (int)g_tmt_interrupted;
    report_meta.incomplete = true;
    fprintf(stderr, "warning: interrupted by signal %d during shutdown\n", interrupted_sig);
  }
#endif

  report_meta.has_gate = true;
  report_meta.gate_fail_on_gaps = cfg.fail_on_gaps;
  report_meta.gate_fail_on_spec_gaps = cfg.fail_on_spec_gaps;
  report_meta.gate_fail_on_timeout = cfg.fail_on_timeout;
  report_meta.gate_has_min_completion_rate = cfg.has_min_completion_rate;
  report_meta.gate_min_completion_rate = cfg.min_completion_rate;

  size_t active_trials = 0, incomplete_trials = 0, unevaluated_trials = 0;
  bool hit_timeout = false, hit_spec_gap = false, hit_gap = false;
  for (size_t i = 0; i < results.count; i++) {
    if (results.items[i].unevaluated) {
      if (!results.items[i].mutant.cand.ignored || cfg.audit_ignores) {
        active_trials++;
        incomplete_trials++;
        unevaluated_trials++;
      }
      continue;
    }
    if (results.items[i].infra_error) {
      /* The verdict of a failed trial says nothing about the mutant. */
      active_trials++;
      incomplete_trials++;
      continue;
    }
    uint8_t v = results.items[i].verdict;
    bool suppressed = results.items[i].suppressed_by_baseline;
    if (v != TmtPulseTypes_verdict_ignored) active_trials++;
    if (v == TmtPulseTypes_verdict_timeout) {
      incomplete_trials++;
      if (cfg.fail_on_timeout) hit_timeout = true;
    }
    if (TmtPulseTypes_gap_fails_gate(v, suppressed, cfg.fail_on_gaps, false)) hit_gap = true;
    if (TmtPulseTypes_gap_fails_gate(v, suppressed, false, cfg.fail_on_spec_gaps)) hit_spec_gap = true;
  }
  const bool hit_unevaluated = unevaluated_trials > 0 ||
                               (!any_infra_error && !cfg.report_only && evaluated_count != mutant_count);
  const size_t completed_ok = active_trials - incomplete_trials;
  const bool below_rate = cfg.has_min_completion_rate && active_trials > 0 &&
                          completed_ok * 100 < active_trials * (size_t)cfg.min_completion_rate;

  /* Every failing condition is listed. exit_code alone decides which one wins. */
  if (interrupted_sig != 0) add_gate_reason(&report_meta, "interrupted");
  if (baseline_write_failed) add_gate_reason(&report_meta, "baseline_write_failed");
  if (checkpoint_read_failed) add_gate_reason(&report_meta, "checkpoint_read_failed");
  if (checkpoint_write_failed) add_gate_reason(&report_meta, "checkpoint_write_failed");
  if (any_infra_error) add_gate_reason(&report_meta, "infra_error");
  if (hit_unevaluated) add_gate_reason(&report_meta, "unevaluated");
  if (hit_gap) add_gate_reason(&report_meta, "unsuppressed_gaps");
  if (hit_spec_gap) add_gate_reason(&report_meta, "unsuppressed_spec_gaps");
  if (hit_timeout) add_gate_reason(&report_meta, "timeout");
  if (below_rate) add_gate_reason(&report_meta, "min_completion_rate");
  if (any_infra_error) {
    fprintf(stderr, "error: %zu/%zu mutant(s) completed with infrastructure errors\n",
            evaluated_count, mutant_count);
  }
  if (hit_unevaluated && interrupted_sig == 0) {
    fprintf(stderr, "error: %zu/%zu mutant(s) were not evaluated\n", unevaluated_trials, mutant_count);
  }
  if (below_rate) {
    fprintf(stderr, "error: completion rate %zu/%zu (%.1f%%) is below --min-completion-rate %u%%\n",
            completed_ok, active_trials,
            (double)completed_ok * 100.0 / (double)active_trials,
            cfg.min_completion_rate);
  }

  bool tool_error = baseline_write_failed || checkpoint_read_failed || checkpoint_write_failed;
  const bool incomplete = any_infra_error || hit_unevaluated || hit_timeout || below_rate;
  const bool gap_found = hit_gap || hit_spec_gap;
  if (incomplete) report_meta.incomplete = true;
  const int exit_code = (int)TmtPulseTypes_exit_code((uint32_t)interrupted_sig, tool_error, incomplete, gap_found);
  report_meta.gate_passed = (exit_code == 0);
  report_meta.gate_exit_code = exit_code;

  ignore_sigpipe_for_output();
  tmt_report_emit_ex(&cfg, &results, &report_meta, stdout);
  if (!flush_stdout_checked()) tool_error = true;

  tmt_wt_snapshot_free(&wt_snap);
  tmt_dep_graph_free(&dep_graph);
  for (size_t i = 0; i < cfg.proof_input_count; i++) free(cfg.proof_inputs[i]);
  free(cfg.proof_inputs);
  if (scratch_dir[0]) tmt_rm_rf(scratch_dir);
  for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
  free(files);
  free(loaded);
  free(mutants);
  free(mutant_file_idx);
  free(trace_entries);
  tmt_baseline_free(baseline_entries, baseline_count);
  free(baseline_entries);
  free(results.items);
  free(checkpoint_done.heads); free(checkpoint_done.rows.items);
  free(prior_killed.heads); free(prior_killed.rows.items);
  free(sampled_prior);
  free(cfg_ptr);
  /* Last, so that a signal during the cleanup still takes precedence. */
#ifndef _WIN32
  if (interrupted_sig == 0) interrupted_sig = (int)g_tmt_interrupted;
#endif
  return (int)TmtPulseTypes_exit_code((uint32_t)interrupted_sig, tool_error, incomplete, gap_found);

failed_run:
  /* Failures after the signal handlers are installed end here, so that a signal during a
     hook, the report, or the cleanup still takes precedence over exit code 1. */
  if (failed_stage || baseline_read_failed) {
    emit_baseline_failure_report(&cfg, failed_stage, err, base_timings, base_timing_count, mutant_count,
                                 checkpoint_read_failed, checkpoint_write_failed, &wt_snap);
  }
  tmt_wt_snapshot_free(&wt_snap);
  tmt_dep_graph_free(&dep_graph);
  for (size_t i = 0; i < cfg.proof_input_count; i++) free(cfg.proof_inputs[i]);
  free(cfg.proof_inputs);
  if (scratch_dir[0]) tmt_rm_rf(scratch_dir);
  free(planned_proof_per_file);
  free(base_timings);
  for (uint32_t fi = 0; fi < file_count; fi++) free(loaded[fi].bytes);
  free(files);
  free(loaded);
  free(mutants);
  free(mutant_file_idx);
  free(checkpoint_done.heads); free(checkpoint_done.rows.items);
  free(prior_killed.heads); free(prior_killed.rows.items);
  free(sampled_prior);
  free(cfg_ptr);
  uint32_t failure_signal = 0;
#ifndef _WIN32
  failure_signal = (uint32_t)g_tmt_interrupted;
#endif
  return (int)TmtPulseTypes_exit_code(failure_signal, true, false, false);
}
