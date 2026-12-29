#ifndef TMT_INTERNAL_H
#define TMT_INTERNAL_H

/* musl exposes realpath through the XSI interface in strict C11 mode. */
#if defined(__linux__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#ifndef _WIN32
#include <signal.h>
#include <stdatomic.h>
extern _Atomic int *g_tmt_command_group;
extern volatile sig_atomic_t g_tmt_interrupted;
#else
#define lstat stat /* links are followed */
#endif

#include "Custard.h"

#define ENDPOINT_REASON "equal endpoints give the same value in both branches"
#define TMT_VERSION "0.23.0"
#define TMT_SCHEMA_VERSION 1
#define TMT_MAX_PATH 1024
#define TMT_SOLVER_FAILURE (-2)
#define TMT_MAX_INCLUDES 32
#define TMT_MAX_RULES 24
#define TMT_MAX_EXCLUDES 64
#define TMT_MAX_CHECKPOINT_INPUTS 64
#define TMT_MAX_CHECKPOINT_ENVS 64
#define TMT_MAX_PRIOR_REPORTS 32
#define TMT_MAX_FILES 1024
#define TMT_MAX_PROOF_DIRS (TMT_MAX_INCLUDES + TMT_MAX_FILES + 32 + 1)
#define TMT_MAX_DEP_NODES 512
#define TMT_MAX_DEP_EDGES 64
#define TMT_MAX_LINE_FILTERS 1024
#define TMT_MAX_GATE_REASONS 16

typedef enum {
  TMT_FMT_AUTO = 0,
  TMT_FMT_TEXT,
  TMT_FMT_JSON,
  TMT_FMT_JSONL,
  TMT_FMT_SARIF,
  TMT_FMT_MARKDOWN
} tmt_format;

typedef struct {
  char file[TMT_MAX_PATH];
  char key[TMT_MAX_PATH];
  uint32_t start_line;
  uint32_t end_line;
  bool is_explicit;
} tmt_line_filter;

typedef struct {
  bool cmd_list;
  bool cmd_list_rules;
  bool cmd_explain;
  bool cmd_version;
  bool cmd_help;
  bool proof_only;
  bool include_specs;
  bool fail_on_gaps;
  bool fail_on_spec_gaps;
  bool fail_on_timeout;
  bool has_min_completion_rate;
  uint32_t min_completion_rate;
  bool require_candidates;
  bool check_dependents;
  bool retest;
  bool report_only;
  bool replace_baseline;
  bool quiet;
  bool verbose;
  bool timeout_explicit;
  bool fast_fn;
  bool pal_equivalence;
  bool sanity_check_test_cmd;
  bool no_fast_stage;
  bool full_mutators;
  bool checkpoint_reset_on_mismatch;
  bool no_config;
  bool audit_ignores;
  bool clean_created;
  bool markdown_summary;
  bool test_timeout_as_killed;

  tmt_format format;
  uint32_t z3rlimit;
  uint32_t timeout_sec;
  uint32_t baseline_timeout_sec;
  uint32_t kill_grace_sec;
  uint32_t concurrency;
  uint32_t sample_prior_killed;
  int32_t shard_index;
  int32_t shard_total;

  char fstar_exe[TMT_MAX_PATH];
  char krml_exe[TMT_MAX_PATH];
  char cache_dir[TMT_MAX_PATH];
  char fstar_args[1024];
  char test_cmd[1024];
  enum { TMT_TEST_AUTO, TMT_TEST_ISOLATED, TMT_TEST_MUTANT_FILE } test_mode;
  char after_abnormal_exit[1024];
  char after_failed_trial[1024];
  char c_file[TMT_MAX_PATH];
  char c_test_cmd[1024];
  char since_rev[128];
  char baseline_in[TMT_MAX_PATH];
  char baseline_out[TMT_MAX_PATH];
  char checkpoint_path[TMT_MAX_PATH];
  FILE *checkpoint_stream;
  int64_t checkpoint_start;
  const char *scratch_dir;
  char work_root[TMT_MAX_PATH];
  char explain_query[TMT_MAX_PATH + 32];
  char explain_from[TMT_MAX_PATH];

  const char *project_config;
  char (*source_files)[TMT_MAX_PATH];
  uint32_t source_count;
  char **proof_inputs;
  size_t proof_input_count;
  char proof_dirs[TMT_MAX_PROOF_DIRS][TMT_MAX_PATH];
  uint32_t proof_dir_count;
  char extra_paths[32][TMT_MAX_PATH];
  char extra_storage[1024];
  char *extra_argv[32];
  int extra_argc;

  char includes[TMT_MAX_INCLUDES][TMT_MAX_PATH];
  uint32_t include_count;

  char exclude_rules[TMT_MAX_RULES][64];
  uint32_t exclude_rule_count;

  char only_rules[TMT_MAX_RULES][64];
  uint32_t only_rule_count;

  char exclude_patterns[TMT_MAX_EXCLUDES][TMT_MAX_PATH];
  uint32_t exclude_pattern_count;

  char checkpoint_inputs[TMT_MAX_CHECKPOINT_INPUTS][TMT_MAX_PATH];
  uint32_t checkpoint_input_count;

  char checkpoint_envs[TMT_MAX_CHECKPOINT_ENVS][128];
  uint32_t checkpoint_env_count;
  bool config_load_failed;
  char config_load_error[512];

  char skip_killed_from[TMT_MAX_PRIOR_REPORTS][TMT_MAX_PATH];
  uint32_t skip_killed_from_count;

  char fn_filters[32][128];
  uint32_t fn_filter_count;

  tmt_line_filter line_filters[TMT_MAX_LINE_FILTERS];
  uint32_t line_filter_count;
  bool has_line_scope;

  char targets[TMT_MAX_FILES][TMT_MAX_PATH];
  uint32_t target_count;
} tmt_config;

typedef struct {
  char file[TMT_MAX_PATH];
  char canonical_file[TMT_MAX_PATH];
  char module_name[128];
  char enclosing_fn[128];
  char source_line[160];
  char source_line_hash[17];
  uint32_t index_in_file;
  TmtPulseTypes_candidate cand;
  char original_text[64];
  char replacement_text[64];
  char finding_id[128];
  char file_hash[17];
  bool is_undo_hunk;
  bool equal_endpoints;
  const char *pal_hint;
} tmt_mutant;

typedef struct {
  uint32_t site_index;
  char fst_file[TMT_MAX_PATH];
  uint32_t fst_line;
  uint64_t eval_count;
  uint8_t op;
  bool has_below;
  int64_t max_below;
  bool has_eq;
  bool has_above;
  int64_t min_above;
  bool rhs_const;
  int64_t rhs_val;
  bool partial;
} tmt_trace_entry;

typedef struct {
  tmt_mutant mutant;
  uint8_t verdict;
  double duration_ms;
  bool proof_passed;
  bool test_ran;
  bool test_failed;
  bool test_timed_out;
  bool has_trace;
  bool reached;
  bool diverged;
  bool has_witness;
  bool infra_error;
  bool grace_exited;
  bool grace_escalated;
  bool ignored_killable;
  bool skipped_from_prior;
  bool sampled_prior_killed;
  bool has_prior_killed;
  uint8_t prior_verdict;
  bool prior_proof_passed;
  bool prior_test_ran;
  bool prior_test_failed;
  bool prior_disagreed;
  bool unevaluated;
  int64_t witness_val;
  int64_t synthesized_threshold;
  bool suppressed_by_baseline;
  char detail[256];
  size_t next_match; /* One-based link in a loaded result index. */
} tmt_trial_result;

typedef struct {
  char id[128];
  char file[TMT_MAX_PATH];
  uint32_t line;
  char rule[64];
  char original[64];
  char replacement[64];
  char enclosing_fn[128];
  char source_line[160];
  char source_line_hash[17];
  bool malformed;
  char *reason;
} tmt_baseline_entry;

typedef enum {
  TMT_BASELINE_NO_MATCH = 0,
  TMT_BASELINE_MATCH = 1,
  TMT_BASELINE_MISMATCH = 2
} tmt_baseline_match_status;

typedef struct {
  char path[TMT_MAX_PATH];
  uint32_t deps[TMT_MAX_DEP_EDGES];
  uint32_t dep_count;
  bool has_rule;
} tmt_dep_node;

typedef struct {
  tmt_dep_node *nodes;
  uint32_t order[TMT_MAX_DEP_NODES];
  uint32_t count;
} tmt_dep_graph;

typedef struct {
  char file[TMT_MAX_PATH];
  double duration_ms;
  char status[16];
} tmt_baseline_timing;

typedef struct {
  bool check_dependents;
  bool audit_ignores;
  bool has_prior_reports;
  bool has_checkpoint;
  size_t checkpoint_reused;
  size_t sampled_prior_killed;
  size_t sampled_prior_disagreed;
  size_t baseline_mismatched;
  bool baseline_skipped;
  char baseline_skip_reason[32];
  bool trace_baseline_failed;
  char trace_warning[512];
  bool incomplete;
  size_t unevaluated_count;
  bool baseline_failed;
  char baseline_stage[32];
  char baseline_error[512];
  const tmt_baseline_timing *baseline_timings;
  size_t baseline_timing_count;
  size_t wt_changed_count;
  size_t wt_cleaned_count;
  char wt_changed_files[20][TMT_MAX_PATH];
  size_t wt_changed_file_count;
  bool has_gate;
  bool gate_passed;
  int gate_exit_code;
  bool gate_fail_on_gaps;
  bool gate_fail_on_spec_gaps;
  bool gate_fail_on_timeout;
  bool gate_has_min_completion_rate;
  uint32_t gate_min_completion_rate;
  char gate_reasons[TMT_MAX_GATE_REASONS][96];
  size_t gate_reason_count;
} tmt_report_meta;

typedef struct {
  tmt_trial_result *items;
  size_t count;
  size_t capacity;
} tmt_result_list;

typedef struct {
  tmt_result_list rows;
  size_t *heads; /* One bucket per allocated row, zero means empty. */
} tmt_result_index;

/* util.c */
char *tmt_read_file(const char *path, size_t *out_len);
bool tmt_write_file(const char *path, const char *data, size_t len);
bool tmt_file_exists(const char *path);
bool tmt_dir_exists(const char *path);
bool tmt_mkdir_p(const char *path);
bool tmt_copy_file(const char *src, const char *dst);
void tmt_rm_rf(const char *path);
double tmt_now_ms(void);
uint64_t tmt_fnv1a64_init(void);
uint64_t tmt_fnv1a64_update(uint64_t h, const char *data, size_t len);
uint64_t tmt_fnv1a64(const char *data, size_t len);
const char *tmt_rule_name(uint32_t rule_id);
void tmt_short_rule_name(const char *rule_name, char *out, size_t cap);
bool tmt_is_valid_rule_name(const char *name);
bool tmt_rule_is_full_only_name(const char *name);
const char *tmt_suggest_rule_name(const char *input);
const char *tmt_suggest_option_name(const char *input);
void tmt_print_rules(FILE *out);
const char *tmt_verdict_name(uint8_t verdict);
bool tmt_validate_output_paths(const tmt_config *cfg, FILE *checkpoint, char *err, size_t err_cap);
bool tmt_hash_proof_inputs(tmt_config *cfg, uint64_t *hash, char *err, size_t err_cap);
bool tmt_check_executable_available(const char *exe, char *resolved, char *err, size_t err_cap);
void tmt_normalize_display_path(const char *work_root, const char *path, char *out, size_t cap);
typedef struct {
  uint32_t offset;
  char name[128];
} tmt_fn_entry;

typedef struct {
  const char *src;
  size_t len;
  uint32_t *line_starts;
  size_t line_count;
  tmt_fn_entry *fns;
  size_t fn_count;
} tmt_file_index;

bool tmt_file_index_build(tmt_file_index *idx, const char *src, size_t len);
bool tmt_equal_endpoints(const tmt_file_index *idx, const TmtPulseTypes_candidate *c);
const char *tmt_pal_equivalence_hint(const tmt_file_index *idx, const TmtPulseTypes_candidate *c, const char *replacement);
void tmt_file_index_free(tmt_file_index *idx);
void tmt_file_index_enclosing_fn(const tmt_file_index *idx, uint32_t offset, char *out, size_t cap);
void tmt_file_index_source_line(const tmt_file_index *idx, uint32_t line_no, char *out, size_t cap);
bool tmt_ignore_matches_rule(const tmt_file_index *idx, uint32_t line_no, uint32_t rule_id);
bool tmt_ignore_matches_candidate(const tmt_file_index *idx, uint32_t line_no, uint32_t col,
                                  uint32_t rule_id, const char *replacement);
size_t tmt_warn_invalid_ignore_directives(const tmt_file_index *idx, const char *file_path, FILE *err_out);
size_t tmt_warn_unused_ignore_directives(const tmt_file_index *idx,
                                         const char *file_path,
                                         const TmtPulseTypes_candidate *cands,
                                         uint32_t cand_count,
                                         const char *src_bytes, size_t src_len,
                                         FILE *err_out);
void tmt_run_after_abnormal_exit(const tmt_config *cfg, const char *mutant_id, const char *reason);
void tmt_run_after_failed_trial(const tmt_config *cfg, const char *mutant_id, const char *outcome);
void tmt_utf8_truncate_inplace(char *s, size_t max_bytes);
void tmt_extract_stderr_excerpt(const char *raw, char *out, size_t out_cap);

static inline bool tmt_rc_is_signal_or_crash(int rc) {
#ifdef _WIN32
  return rc < 0 && rc != -1;
#else
  return rc <= -1000;
#endif
}

static inline bool tmt_shell_rc_is_signal_or_crash(int rc) {
#ifdef _WIN32
  return rc < 0 && rc != -1;
#else
  return rc <= -1000 || (rc > 128 && rc < 255);
#endif
}

void tmt_extract_module_name(const char *src, size_t len, char *out, size_t cap);
void tmt_find_enclosing_fn(const char *src, size_t len, size_t offset, char *out, size_t cap);
void tmt_extract_source_line(const char *src, size_t len, uint32_t line_no, char *out, size_t cap);
void tmt_normalize_source_context(const char *src, char *out, size_t out_cap);
void tmt_hash_source_line_normalized(const tmt_file_index *idx, uint32_t line_no,
                                     char *out, size_t out_cap);
bool tmt_compute_replacement(const TmtPulseTypes_candidate *c,
                             const char *src, size_t src_len,
                             char *orig_out, size_t orig_cap,
                             char *repl_out, size_t repl_cap);
void tmt_make_finding_id(const char *file, const TmtPulseTypes_candidate *c,
                         const char *orig_text, const char *repl_text,
                         char *out, size_t out_cap);
int tmt_run_cmd_timeout_ex(char *const argv[], const char *cwd,
                           uint32_t timeout_sec, uint32_t kill_grace_sec,
                           bool *timed_out, bool *grace_escalated,
                           char *err_buf, size_t err_cap);
int tmt_run_cmd_timeout(char *const argv[], const char *cwd,
                        uint32_t timeout_sec, uint32_t kill_grace_sec,
                        bool *timed_out,
                        char *err_buf, size_t err_cap);
int tmt_run_shell_mutant(const char *cmd, const char *cwd, const char *path, const char *rel,
                         uint32_t timeout_sec, uint32_t kill_grace_sec,
                         bool *timed_out, bool *grace_escalated, char *err_buf, size_t err_cap);
int tmt_run_shell_timeout_capture_ex(const char *cmd, const char *cwd,
                                     const char *extra_env_key, const char *extra_env_val,
                                     uint32_t timeout_sec, uint32_t kill_grace_sec,
                                     bool *timed_out, bool *grace_escalated,
                                     char *err_buf, size_t err_cap);
int tmt_run_shell_timeout_capture(const char *cmd, const char *cwd,
                                  const char *extra_env_key, const char *extra_env_val,
                                  uint32_t timeout_sec, uint32_t kill_grace_sec,
                                  bool *timed_out,
                                  char *err_buf, size_t err_cap);
int tmt_run_shell_timeout(const char *cmd, const char *cwd,
                          const char *extra_env_key, const char *extra_env_val,
                          uint32_t timeout_sec, uint32_t kill_grace_sec,
                          bool *timed_out);
typedef enum {
  TMT_HASH_OK = 0,
  TMT_HASH_MISSING = 1,
  TMT_HASH_ERROR = 2
} tmt_hash_file_status;

tmt_hash_file_status tmt_hash_file_digest(const char *path, uint64_t *digest_out, uint64_t *size_out);
uint64_t tmt_hash_workspace_test_inputs(uint64_t h, const char *work_root,
                                        const char *skip_path1,
                                        const char *skip_path2,
                                        const char *skip_path3);
typedef struct {
  char (*keys)[TMT_MAX_PATH];
  uint32_t fst_count;
  uint32_t fsti_count;
  uint32_t explicit_fsti_targets;
  uint32_t explicit_non_fst_targets;
} tmt_collect_stats;

bool tmt_collect_fst_files(const char *path, char files[][TMT_MAX_PATH],
                           uint32_t *count, uint32_t max_files, bool *overflowed);
bool tmt_collect_fst_files_ex(const char *path, char files[][TMT_MAX_PATH],
                              uint32_t *count, uint32_t max_files, bool *overflowed,
                              tmt_collect_stats *stats);
bool tmt_collect_fst_files_in_root(const char *work_root, const char *path,
                                   char files[][TMT_MAX_PATH],
                                   uint32_t *count, uint32_t max_files, bool *overflowed,
                                   tmt_collect_stats *stats);
void tmt_json_escape(FILE *out, const char *s);

typedef struct {
  char *rel_path;
  bool is_dir;
  uint64_t size;
  int64_t mtime_sec;
  int64_t mtime_nsec;
  bool has_id;
  uint64_t dev;
  uint64_t ino;
} tmt_wt_entry;

typedef struct {
  uint64_t dev;
  uint64_t ino;
} tmt_wt_file_id;

typedef struct {
  char root[TMT_MAX_PATH];
  tmt_wt_entry *entries;
  size_t count;
  size_t cap;
  tmt_wt_file_id *file_ids;
  size_t file_id_count;
  bool truncated;
  bool active;
  char skip_paths[10][TMT_MAX_PATH];
  size_t skip_path_count;
  char skip_dir_rel[TMT_MAX_PATH];
  char raw_skip_paths[4][TMT_MAX_PATH];
  size_t raw_skip_count;
  tmt_wt_file_id skip_ids[8];
  size_t skip_id_count;
} tmt_wt_snapshot;

typedef struct {
  size_t created_count;
  size_t modified_count;
  size_t cleaned_files;
  size_t cleaned_dirs;
  size_t remaining_created;
  bool snapshot_truncated;
  char sample_paths[20][TMT_MAX_PATH];
  size_t sample_count;
} tmt_wt_diff_report;

void tmt_wt_snapshot_capture(tmt_wt_snapshot *snap, const tmt_config *cfg, const char *scratch_dir);
void tmt_wt_snapshot_free(tmt_wt_snapshot *snap);
void tmt_wt_snapshot_reconcile(const tmt_wt_snapshot *before, bool clean_created,
                               tmt_wt_diff_report *out);
void tmt_wt_emit_diagnostics(const tmt_wt_diff_report *diff, bool clean_created,
                             bool quiet, FILE *err_out);
void tmt_format_duration_eta(double sec, char *out, size_t cap);
void tmt_format_eta_label(double min_sec, double max_sec, char *out, size_t cap);
bool tmt_estimate_initial_eta_range(size_t proof_trials,
                                    size_t l2_only_trials,
                                    double total_proof_work_sec,
                                    double max_proof_trial_sec,
                                    bool has_fstar_baseline,
                                    double l2_base_sec,
                                    bool has_l2_baseline,
                                    uint32_t workers,
                                    double *min_est_sec_out,
                                    double *max_est_sec_out);
bool tmt_line_file_matches(const char *candidate_path, const char *filter_file);

/* config.c */
void tmt_config_init(tmt_config *cfg);
bool tmt_argv_has_no_config(int argc, char **argv);
void tmt_config_load_project_file(tmt_config *cfg, const char *path);
bool tmt_config_parse_args(tmt_config *cfg, int argc, char **argv, char *err, size_t err_cap);
void tmt_config_autodiscover(tmt_config *cfg);
void tmt_print_help(FILE *out);
bool tmt_rule_selected(const tmt_config *cfg, uint32_t rule_id);
bool tmt_fn_selected(const tmt_config *cfg, const char *fn_name);
bool tmt_line_selected(const tmt_config *cfg, const char *file, uint32_t line);
bool tmt_glob_match(const char *pattern, const char *str);
bool tmt_path_excluded(const tmt_config *cfg, const char *raw_path, const char *canonical_path);
bool tmt_load_git_diff_lines(tmt_config *cfg, const char *rev, char *err, size_t err_cap);

/* fstar_oracle.c */
bool tmt_fstar_prepare(tmt_config *cfg, char *err, size_t err_cap);
void tmt_dep_graph_free(tmt_dep_graph *g);
bool tmt_fstar_build_dep_graph(const tmt_config *cfg,
                               char files[][TMT_MAX_PATH], uint32_t file_count,
                               tmt_dep_graph *out_graph,
                               int *abnormal_kind_out,
                               char *err, size_t err_cap);
bool tmt_fstar_cache_available(const char *dir);

bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const uint32_t *input_index, const char *cache_dir,
                                    double *max_file_sec,
                                    const tmt_dep_graph *reverse_graph, const char *seed_cache,
                                    tmt_baseline_timing *timings_out, size_t max_timings,
                                    size_t *timing_count_out,
                                    int *abnormal_kind_out,
                                    char *err, size_t err_cap);
/* UINT32_MAX indicates that the requested module is absent. */
uint32_t tmt_fstar_count_reverse_dependents(const tmt_dep_graph *g, const char *mut_file);
bool tmt_fstar_check_mutant(const tmt_config *cfg,
                            const tmt_mutant *m,
                            const char *src_bytes, size_t src_len,
                            const char *baseline_cache_dir,
                            const char *worker_dir,
                            const tmt_dep_graph *dep_graph,
                            bool *proof_passed, bool *timed_out,
                            bool *grace_exited, bool *grace_escalated,
                            bool *abnormal_signal,
                            char *detail, size_t detail_cap);

/* c_oracle.c */
bool tmt_test_uses_mutant_file(const tmt_config *cfg);
bool tmt_c_check_baseline_test_cmd(const tmt_config *cfg,
                                   const char *sample_file,
                                   const char *sample_bytes, size_t sample_len,
                                   const char *scratch_dir,
                                   tmt_baseline_timing *timing_out,
                                   int *abnormal_kind_out,
                                   char *err, size_t err_cap);
bool tmt_c_run_test_cmd_on_mutant(const tmt_config *cfg,
                                  const tmt_mutant *m,
                                  const char *src_bytes, size_t src_len,
                                  const char *worker_dir,
                                  bool *test_failed, bool *timed_out,
                                  bool *grace_exited, bool *grace_escalated,
                                  bool *abnormal_signal,
                                  char *detail, size_t detail_cap);
size_t tmt_c_run_trace_baseline(const tmt_config *cfg,
                                const char *scratch_dir,
                                tmt_trace_entry *entries, size_t max_entries,
                                bool *failed_out, char *warn_buf, size_t warn_cap);
void tmt_c_enrich_with_trace(tmt_trial_result *res,
                             const tmt_trace_entry *entries, size_t entry_count);

/* config.c */
bool cfg_read_json_string(char *json, uint32_t len, TmtPulseConfig_token tok,
                          char *out, size_t cap, bool *overflow_out);

/* report.c */
bool tmt_baseline_load(const char *path, tmt_baseline_entry *entries, size_t *count, size_t max_entries);
void tmt_baseline_free(tmt_baseline_entry *entries, size_t count);
tmt_baseline_match_status tmt_baseline_match_mutant(const tmt_baseline_entry *entries, size_t count,
                                                    const tmt_mutant *m,
                                                    char *mismatch_detail, size_t detail_cap);
bool tmt_baseline_save(const char *path, const tmt_result_list *results,
                       const tmt_baseline_entry *existing, size_t existing_count);
bool tmt_baseline_save_ex(const char *path, const tmt_result_list *results,
                          const tmt_baseline_entry *existing, size_t existing_count,
                          bool merge_out_of_scope,
                          size_t *preserved_out, size_t *removed_out);
bool tmt_baseline_save_scoped(const char *path, const tmt_result_list *results,
                              const tmt_baseline_entry *existing, size_t existing_count,
                              bool merge_out_of_scope, bool preserve_full_only_rules,
                              size_t *preserved_out, size_t *removed_out, const tmt_config *cfg);
bool tmt_checkpoint_load(const char *path, const char *expected_ctx,
                         tmt_result_list *done, size_t *mismatched_out);
bool tmt_checkpoint_load_ex(const char *path, const char *expected_ctx,
                            const char *expected_proof_ctx, bool reuse_proof_only,
                            tmt_result_list *done, size_t *mismatched_out, size_t *damaged_out,
                            FILE *matching_out);
bool tmt_checkpoint_reset_stale(const char *path, const char *expected_ctx, const tmt_config *cfg);
bool tmt_checkpoint_append(const char *path, const char *ctx, const tmt_trial_result *res);
bool tmt_checkpoint_append_ex(const char *path, const char *ctx, const char *proof_ctx,
                              const tmt_trial_result *res, tmt_config *cfg);
bool tmt_prior_report_load_killed(const char *path, tmt_result_index *out_killed,
                                  char *err, size_t err_cap);
void tmt_report_emit(const tmt_config *cfg, const tmt_result_list *results, FILE *out);
void tmt_report_emit_ex(const tmt_config *cfg, const tmt_result_list *results,
                        const tmt_report_meta *meta, FILE *out);
int tmt_explain_from_json(const tmt_config *cfg, const char *json_data, size_t json_len,
                          const char *query, FILE *out, FILE *err_out);
void tmt_md_escape_cell(FILE *out, const char *s);
void tmt_append_layer2_outcome(char *detail, size_t cap, bool test_ran, bool test_failed,
                               bool test_timed_out);
void tmt_md_code_span_cell(FILE *out, const char *s);
bool tmt_sarif_encode_relative_uri(const char *path, char *out, size_t cap);
bool tmt_sarif_encode_uri(const char *path, char *out, size_t cap);
char *tmt_read_stream_all(FILE *fp, size_t max_bytes, size_t *out_len, bool *overflow_out);

#endif
