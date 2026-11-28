#ifndef TMT_INTERNAL_H
#define TMT_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#include "Custard.h"

#define TMT_VERSION "0.3.0"
#define TMT_SCHEMA_VERSION 1
#define TMT_MAX_PATH 1024
#define TMT_MAX_INCLUDES 32
#define TMT_MAX_RULES 24
#define TMT_MAX_EXCLUDES 64
#define TMT_MAX_FILES 1024
#define TMT_MAX_LINE_FILTERS 1024

typedef enum {
  TMT_FMT_AUTO = 0,
  TMT_FMT_TEXT,
  TMT_FMT_JSON,
  TMT_FMT_JSONL,
  TMT_FMT_SARIF
} tmt_format;

typedef struct {
  char file[TMT_MAX_PATH];
  uint32_t start_line;
  uint32_t end_line;
} tmt_line_filter;

typedef struct {
  bool cmd_list;
  bool cmd_list_rules;
  bool cmd_version;
  bool cmd_help;
  bool proof_only;
  bool include_specs;
  bool fail_on_gaps;
  bool fail_on_spec_gaps;
  bool undo_changes;
  bool quiet;
  bool timeout_explicit;
  bool fast_fn;
  bool no_fast_stage;
  bool full_mutators;
  bool checkpoint_reset_on_mismatch;

  tmt_format format;
  uint32_t z3rlimit;
  uint32_t timeout_sec;
  uint32_t kill_grace_sec;
  uint32_t concurrency;
  int32_t shard_index;
  int32_t shard_total;

  char fstar_exe[TMT_MAX_PATH];
  char krml_exe[TMT_MAX_PATH];
  char cache_dir[TMT_MAX_PATH];
  char fstar_args[1024];
  char test_cmd[1024];
  char c_file[TMT_MAX_PATH];
  char c_test_cmd[1024];
  char since_rev[128];
  char baseline_in[TMT_MAX_PATH];
  char baseline_out[TMT_MAX_PATH];
  char checkpoint_path[TMT_MAX_PATH];
  char work_root[TMT_MAX_PATH];

  char includes[TMT_MAX_INCLUDES][TMT_MAX_PATH];
  uint32_t include_count;

  char exclude_rules[TMT_MAX_RULES][64];
  uint32_t exclude_rule_count;

  char only_rules[TMT_MAX_RULES][64];
  uint32_t only_rule_count;

  char exclude_patterns[TMT_MAX_EXCLUDES][TMT_MAX_PATH];
  uint32_t exclude_pattern_count;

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
  uint32_t index_in_file;
  TmtPulseTypes_candidate cand;
  char original_text[64];
  char replacement_text[64];
  char finding_id[128];
  bool is_undo_hunk;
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
} tmt_trace_entry;

typedef struct {
  tmt_mutant mutant;
  uint8_t verdict;
  double duration_ms;
  bool proof_passed;
  bool test_ran;
  bool test_failed;
  bool has_trace;
  bool reached;
  bool diverged;
  bool has_witness;
  bool infra_error;
  int64_t witness_val;
  int64_t synthesized_threshold;
  bool suppressed_by_baseline;
  char detail[256];
} tmt_trial_result;

typedef struct {
  char id[128];
  char *reason;
} tmt_baseline_entry;

typedef struct {
  tmt_trial_result *items;
  size_t count;
  size_t capacity;
} tmt_result_list;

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
bool tmt_is_valid_rule_name(const char *name);
void tmt_print_rules(FILE *out);
const char *tmt_verdict_name(uint8_t verdict);
bool tmt_check_executable_available(const char *exe, char *err, size_t err_cap);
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
void tmt_file_index_free(tmt_file_index *idx);
void tmt_file_index_enclosing_fn(const tmt_file_index *idx, uint32_t offset, char *out, size_t cap);
void tmt_file_index_source_line(const tmt_file_index *idx, uint32_t line_no, char *out, size_t cap);
bool tmt_ignore_matches_rule(const tmt_file_index *idx, uint32_t line_no, uint32_t rule_id);

void tmt_extract_module_name(const char *src, size_t len, char *out, size_t cap);
void tmt_find_enclosing_fn(const char *src, size_t len, size_t offset, char *out, size_t cap);
void tmt_extract_source_line(const char *src, size_t len, uint32_t line_no, char *out, size_t cap);
bool tmt_compute_replacement(const TmtPulseTypes_candidate *c,
                             const char *src, size_t src_len,
                             char *orig_out, size_t orig_cap,
                             char *repl_out, size_t repl_cap);
void tmt_make_finding_id(const char *file, const TmtPulseTypes_candidate *c,
                         const char *orig_text, const char *repl_text,
                         char *out, size_t out_cap);
int tmt_run_cmd_timeout(char *const argv[], const char *cwd,
                        uint32_t timeout_sec, uint32_t kill_grace_sec,
                        bool *timed_out,
                        char *err_buf, size_t err_cap);
int tmt_run_shell_timeout(const char *cmd, const char *cwd,
                          const char *extra_env_key, const char *extra_env_val,
                          uint32_t timeout_sec, uint32_t kill_grace_sec,
                          bool *timed_out);
bool tmt_collect_fst_files(const char *path, char files[][TMT_MAX_PATH],
                           uint32_t *count, uint32_t max_files, bool *overflowed);
void tmt_json_escape(FILE *out, const char *s);

/* config.c */
void tmt_config_init(tmt_config *cfg);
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
bool tmt_fstar_build_baseline_cache(const tmt_config *cfg,
                                    char files[][TMT_MAX_PATH], uint32_t file_count,
                                    const char *cache_dir,
                                    double *max_file_sec,
                                    char *err, size_t err_cap);
bool tmt_fstar_check_mutant(const tmt_config *cfg,
                            const tmt_mutant *m,
                            const char *src_bytes, size_t src_len,
                            const char *baseline_cache_dir,
                            const char *worker_dir,
                            bool *proof_passed, bool *timed_out,
                            char *detail, size_t detail_cap);

/* c_oracle.c */
bool tmt_c_check_baseline_test_cmd(const tmt_config *cfg,
                                   const char *sample_file,
                                   const char *sample_bytes, size_t sample_len,
                                   const char *scratch_dir,
                                   char *err, size_t err_cap);
bool tmt_c_run_test_cmd_on_mutant(const tmt_config *cfg,
                                  const tmt_mutant *m,
                                  const char *src_bytes, size_t src_len,
                                  const char *worker_dir,
                                  bool *test_failed, bool *timed_out);
size_t tmt_c_run_trace_baseline(const tmt_config *cfg,
                                const char *scratch_dir,
                                tmt_trace_entry *entries, size_t max_entries);
void tmt_c_enrich_with_trace(tmt_trial_result *res,
                             const tmt_trace_entry *entries, size_t entry_count);

/* report.c */
bool tmt_baseline_load(const char *path, tmt_baseline_entry *entries, size_t *count, size_t max_entries);
void tmt_baseline_free(tmt_baseline_entry *entries, size_t count);
bool tmt_baseline_save(const char *path, const tmt_result_list *results,
                       const tmt_baseline_entry *existing, size_t existing_count);
bool tmt_checkpoint_load(const char *path, const char *expected_ctx,
                         tmt_result_list *done, size_t *mismatched_out);
bool tmt_checkpoint_reset_stale(const char *path, const char *expected_ctx);
bool tmt_checkpoint_append(const char *path, const char *ctx, const tmt_trial_result *res);
void tmt_report_emit(const tmt_config *cfg, const tmt_result_list *results, FILE *out);

#endif
