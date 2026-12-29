#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "tmt_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

void tmt_config_init(tmt_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->format = TMT_FMT_AUTO;
  cfg->fail_on_gaps = true;
  cfg->z3rlimit = 20;
  cfg->timeout_sec = 30;
  cfg->kill_grace_sec = 2;
#ifdef _WIN32
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  long ncpu = (long)si.dwNumberOfProcessors;
#else
  long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
#endif
  if (ncpu < 1) ncpu = 2;
  if (ncpu > 8) ncpu = 8;
  cfg->concurrency = (uint32_t)ncpu;
  cfg->shard_index = -1;
  cfg->shard_total = 0;
#ifdef _WIN32
  if (!_getcwd(cfg->work_root, (int)sizeof(cfg->work_root))) {
    snprintf(cfg->work_root, sizeof(cfg->work_root), ".");
  }
#else
  if (!getcwd(cfg->work_root, sizeof(cfg->work_root))) {
    snprintf(cfg->work_root, sizeof(cfg->work_root), ".");
  }
#endif
}

static bool valid_env_key_name(const char *k) {
  if (!k || !k[0]) return false;
  size_t n = strlen(k);
  if (n >= 128) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)k[i];
    if (c <= 0x20 || c == 0x7f || c == '=') return false;
  }
  return true;
}

/* Decodes a string token. TmtPulseText (verified) keeps every read inside the token and
   accepts only valid escapes, surrogate pairs, and UTF-8. On failure out is an empty string. */
bool cfg_read_json_string(char *json, uint32_t len, TmtPulseConfig_token tok,
                          char *out, size_t cap, bool *overflow_out) {
  const uint32_t closing_quote = tok.stop - 1;
  size_t used = 0;
  *overflow_out = false;
  for (uint32_t at = tok.first + 1; at < closing_quote;) {
    TmtPulseText_character ch = TmtPulseText_next_character((uint8_t *)json, len, closing_quote, at);
    if (ch.width == 0) {
      if (cap > 0) out[0] = '\0';
      return false;
    }
    TmtPulseText_utf8 enc = TmtPulseText_utf8_encode(ch.code);
    const uint8_t bytes[4] = { enc.b0, enc.b1, enc.b2, enc.b3 };
    if (used + enc.length < cap) {
      memcpy(out + used, bytes, enc.length);
      used += enc.length;
    } else {
      *overflow_out = true;
    }
    at += ch.width;
  }
  if (cap > 0) out[used] = '\0';
  return true;
}

static bool parse_test_mode(tmt_config *cfg, const char *mode) {
  if (strcmp(mode, "auto") == 0) cfg->test_mode = TMT_TEST_AUTO;
  else if (strcmp(mode, "isolated") == 0) cfg->test_mode = TMT_TEST_ISOLATED;
  else if (strcmp(mode, "mutant-file") == 0) cfg->test_mode = TMT_TEST_MUTANT_FILE;
  else return false;
  return true;
}

/* Reads the project configuration strictly. Malformed JSON, an unknown or repeated key, a
   wrong type, or an out-of-range value sets config_load_failed. TmtPulseConfig (verified)
   decides tokens, grammar, types, and integer ranges, and TmtPulseText (verified) decodes
   characters. Values are never echoed because commands may contain credentials. */
void tmt_config_load_project_file(tmt_config *cfg, const char *path) {
#define CFG_FAIL(...) do { \
    cfg->config_load_failed = true; \
    snprintf(cfg->config_load_error, sizeof(cfg->config_load_error), __VA_ARGS__); \
    free(json); \
    return; \
  } while (0)
#define STR(k, f)          { k, &TmtPulseConfig_ty_string, offsetof(tmt_config, f), sizeof(cfg->f), 0, 0, 0 }
#define UINT(k, f, lo, hi) { k, &TmtPulseConfig_ty_uint, offsetof(tmt_config, f), 0, 0, lo, hi }
#define BOOL(k, f)         { k, &TmtPulseConfig_ty_bool, offsetof(tmt_config, f), 0, 0, 0, 0 }
#define LIST(k, f, n, max) { k, &TmtPulseConfig_ty_list, offsetof(tmt_config, f), sizeof(cfg->f[0]), offsetof(tmt_config, n), 0, max }
  static const struct {
    const char *key;
    const uint8_t *type;
    size_t offset;
    size_t cap;          /* bytes per string */
    size_t count_offset; /* lists only */
    uint32_t low, high;  /* integer range; for lists, high is the maximum entry count */
  } keys[] = {
    /* The first two have no string buffer of their own. */
    { "$schema", &TmtPulseConfig_ty_string, 0, 0, 0, 0, 0 },
    { "testMode", &TmtPulseConfig_ty_string, 0, 0, 0, 0, 0 },
    STR("fstar", fstar_exe), STR("krml", krml_exe), STR("fstarArgs", fstar_args),
    STR("testCmd", test_cmd), STR("cFile", c_file), STR("cTestCmd", c_test_cmd),
    STR("afterAbnormalExit", after_abnormal_exit), STR("afterFailedTrial", after_failed_trial),
    STR("baseline", baseline_in),
    LIST("include", includes, include_count, TMT_MAX_INCLUDES),
    LIST("exclude", exclude_patterns, exclude_pattern_count, TMT_MAX_EXCLUDES),
    LIST("checkpointInputs", checkpoint_inputs, checkpoint_input_count, TMT_MAX_CHECKPOINT_INPUTS),
    LIST("checkpointEnv", checkpoint_envs, checkpoint_env_count, TMT_MAX_CHECKPOINT_ENVS),
    LIST("skipKilledFrom", skip_killed_from, skip_killed_from_count, TMT_MAX_PRIOR_REPORTS),
    UINT("z3rlimit", z3rlimit, 0, UINT32_MAX),
    UINT("timeout", timeout_sec, 0, 86400),
    UINT("baselineTimeout", baseline_timeout_sec, 1, 86400),
    UINT("killGrace", kill_grace_sec, 0, 3600),
    UINT("concurrency", concurrency, 1, UINT32_MAX),
    UINT("samplePriorKilled", sample_prior_killed, 0, 1000000),
    UINT("minCompletionRate", min_completion_rate, 0, 100),
    BOOL("proofOnly", proof_only), BOOL("auditIgnores", audit_ignores),
    BOOL("cleanCreated", clean_created), BOOL("markdownSummary", markdown_summary),
    BOOL("testTimeoutAsKilled", test_timeout_as_killed),
    BOOL("failOnGaps", fail_on_gaps), BOOL("failOnSpecGaps", fail_on_spec_gaps),
    BOOL("failOnTimeout", fail_on_timeout), BOOL("requireCandidates", require_candidates),
    BOOL("checkDependents", check_dependents), BOOL("retest", retest),
    BOOL("replaceBaseline", replace_baseline),
    BOOL("checkpointResetOnMismatch", checkpoint_reset_on_mismatch)
  };
#undef STR
#undef UINT
#undef BOOL
#undef LIST
  const size_t key_count = sizeof(keys) / sizeof(keys[0]);
  size_t len = 0;
  char *json = NULL;
  struct stat st;
  if (stat(path, &st) == 0 && !S_ISREG(st.st_mode)) CFG_FAIL("config file '%s' is not a regular file", path);
  FILE *fp = fopen(path, "rb");
  if (!fp) CFG_FAIL("cannot read config file '%s'", path);
  bool too_large = false;
  json = tmt_read_stream_all(fp, 1048576U, &len, &too_large);
  fclose(fp);
  if (too_large) CFG_FAIL("config file '%s' exceeds 1 MiB", path);
  if (!json) CFG_FAIL("cannot read config file '%s'", path);

  bool seen[sizeof(keys) / sizeof(keys[0])] = { false };
  size_t k = 0;
  uint32_t pos = TmtPulseText_document_start((uint8_t *)json, (uint32_t)len);
  unsigned line = 1;
  uint32_t line_pos = 0; /* newlines before this offset are counted */
  uint8_t state = TmtPulseConfig_st_start;
  while (state != TmtPulseConfig_st_accepted) {
    TmtPulseConfig_token tok = TmtPulseConfig_next_token((uint8_t *)json, (uint32_t)len, pos);
    bool in_value = state == TmtPulseConfig_st_value;
    bool in_item = state == TmtPulseConfig_st_first_item || state == TmtPulseConfig_st_item;
    bool in_key = state == TmtPulseConfig_st_first_key || state == TmtPulseConfig_st_key;
    for (; line_pos < tok.first; line_pos++) line += json[line_pos] == '\n';

    if (in_value && tok.kind != TmtPulseConfig_tok_invalid && tok.kind != TmtPulseConfig_tok_end &&
        !TmtPulseConfig_value_has_type(*keys[k].type, tok.kind)) {
      if (*keys[k].type == TmtPulseConfig_ty_uint) {
        CFG_FAIL("invalid %s in '%s' line %u (expected integer %u..%u)",
                 keys[k].key, path, line, keys[k].low, keys[k].high);
      }
      CFG_FAIL("invalid %s in '%s' line %u (expected %s)", keys[k].key, path, line,
               *keys[k].type == TmtPulseConfig_ty_bool ? "true or false"
               : *keys[k].type == TmtPulseConfig_ty_list ? "string or array of strings" : "string");
    }
    state = TmtPulseConfig_grammar_step(state, tok.kind);
    if (state == TmtPulseConfig_st_error) {
      if (in_item && tok.kind != TmtPulseConfig_tok_invalid && tok.kind != TmtPulseConfig_tok_end) {
        CFG_FAIL("invalid %s in '%s' line %u (expected string or array of strings)", keys[k].key, path, line);
      }
      CFG_FAIL("invalid JSON in '%s' line %u", path, line);
    }
    pos = tok.stop;

    if (in_key && tok.kind == TmtPulseConfig_tok_string) {
      char name[128] = "";
      bool overflow = false;
      if (!cfg_read_json_string(json, (uint32_t)len, tok, name, sizeof(name), &overflow)) {
        CFG_FAIL("invalid string escape or UTF-8 in '%s' line %u", path, line);
      }
      for (k = 0; k < key_count && (overflow || strcmp(name, keys[k].key) != 0); k++) {}
      if (k == key_count) {
        /* Print up to 100 bytes of the raw token, cut between characters. Characters that
           could disturb a terminal are escaped. */
        char shown[101] = "\"";
        size_t used = 1;
        uint32_t at = tok.first + 1;
        while (at < tok.stop - 1) {
          TmtPulseText_character ch = TmtPulseText_next_character((uint8_t *)json, (uint32_t)len, tok.stop - 1, at);
          char piece[16];
          int size = json[at] != '\\' && TmtPulseText_is_unprintable(ch.code)
            ? snprintf(piece, sizeof(piece), "\\u%04X", (unsigned)ch.code)
            : snprintf(piece, sizeof(piece), "%.*s", (int)ch.width, json + at);
          if (used + (size_t)size >= sizeof(shown)) break;
          memcpy(shown + used, piece, (size_t)size);
          used += (size_t)size;
          at += ch.width;
        }
        if (at == tok.stop - 1 && used + 1 < sizeof(shown)) shown[used++] = '"';
        shown[used] = '\0';
        CFG_FAIL("unknown config key %s in '%s' line %u (targeted-mutation-fstar %s)",
                 shown, path, line, TMT_VERSION);
      }
      if (seen[k]) CFG_FAIL("duplicate config key \"%s\" in '%s' line %u", keys[k].key, path, line);
      seen[k] = true;
    } else if ((in_value || in_item) && tok.kind == TmtPulseConfig_tok_string) {
      char text[1024] = "";
      bool overflow = false;
      if (!cfg_read_json_string(json, (uint32_t)len, tok, text, sizeof(text), &overflow)) {
        CFG_FAIL("invalid string escape or UTF-8 in %s in '%s' line %u", keys[k].key, path, line);
      }
      bool is_list = *keys[k].type == TmtPulseConfig_ty_list;
      size_t cap = keys[k].cap ? keys[k].cap : sizeof(text);
      if (overflow || strlen(text) >= cap) {
        CFG_FAIL("%s in '%s' line %u is too long (max %zu bytes)", keys[k].key, path, line, cap - 1);
      }
      if (is_list) {
        uint32_t *count = (uint32_t *)(void *)((char *)cfg + keys[k].count_offset);
        if (strcmp(keys[k].key, "checkpointEnv") == 0 && !valid_env_key_name(text)) {
          CFG_FAIL("invalid checkpointEnv entry in '%s' line %u (expected variable name without '=', whitespace, or control chars)", path, line);
        }
        if (!text[0]) CFG_FAIL("empty %s entry in '%s' line %u", keys[k].key, path, line);
        if (*count >= keys[k].high) {
          CFG_FAIL("too many %s entries in '%s' (max %u)", keys[k].key, path, keys[k].high);
        }
        memcpy((char *)cfg + keys[k].offset + (size_t)(*count)++ * cap, text, strlen(text) + 1);
      } else if (strcmp(keys[k].key, "testMode") == 0) {
        if (!parse_test_mode(cfg, text)) {
          CFG_FAIL("invalid testMode in '%s' line %u (expected auto|isolated|mutant-file)", path, line);
        }
      } else if (keys[k].cap) {
        memcpy((char *)cfg + keys[k].offset, text, strlen(text) + 1);
      }
    } else if (in_value && tok.kind == TmtPulseConfig_tok_uint) {
      TmtPulseConfig_bounded_uint n = TmtPulseConfig_read_uint(
        (uint8_t *)json, (uint32_t)len, tok.first, tok.stop, keys[k].low, keys[k].high);
      if (!n.in_range) {
        CFG_FAIL("invalid %s in '%s' line %u (expected integer %u..%u)",
                 keys[k].key, path, line, keys[k].low, keys[k].high);
      }
      memcpy((char *)cfg + keys[k].offset, &n.value, sizeof(n.value));
      if (strcmp(keys[k].key, "timeout") == 0) cfg->timeout_explicit = true;
      if (strcmp(keys[k].key, "minCompletionRate") == 0) cfg->has_min_completion_rate = true;
    } else if (in_value && tok.kind != TmtPulseConfig_tok_lbracket) {
      bool on = tok.kind == TmtPulseConfig_tok_true;
      memcpy((char *)cfg + keys[k].offset, &on, sizeof(on));
    }
  }
  free(json);
#undef CFG_FAIL
}

static bool parse_line_filter(const char *arg, tmt_line_filter *out) {
  const char *colon = strrchr(arg, ':');
  if (!colon || colon == arg) return false;
  size_t flen = (size_t)(colon - arg);
  if (flen >= sizeof(out->file)) return false;
  memcpy(out->file, arg, flen);
  out->file[flen] = '\0';

  const char *range = colon + 1;
  if (!isdigit((unsigned char)range[0])) return false;
  char *end = NULL;
  unsigned long s = strtoul(range, &end, 10);
  if (end == range || s == 0 || s > 4294967295UL) return false;
  unsigned long e = s;
  if (*end == '-') {
    if (!isdigit((unsigned char)end[1])) return false;
    char *end2 = NULL;
    e = strtoul(end + 1, &end2, 10);
    if (end2 == end + 1 || *end2 != '\0' || e < s || e > 4294967295UL) return false;
  } else if (*end != '\0') {
    return false;
  }
  out->start_line = (uint32_t)s;
  out->end_line = (uint32_t)e;
  return true;
}

static bool option_takes_value(const char *a) {
  static const char *const opts[] = {
    "--min-completion-rate", "--checkpoint-input", "--checkpoint-env", "--fstar", "--krml",
    "-I", "--include", "--cache-dir", "--fstar-args", "--test-cmd", "--test-mode",
    "--after-abnormal-exit", "--after-failed-trial", "--c-file", "--c-test-cmd",
    "--z3rlimit", "--timeout", "--baseline-timeout", "--kill-grace",
    "--exclude", "--mutators", "--profile", "--fn", "-j", "--concurrency",
    "--since", "--baseline", "--baseline-in", "--write-baseline", "--checkpoint", "--skip-killed-from",
    "--sample-prior-killed",
    "--exclude-rule", "--only-rule", "--lines", "--shard", "--format", "--from"
  };
  size_t n = sizeof(opts) / sizeof(opts[0]);
  for (size_t i = 0; i < n; i++) {
    if (strcmp(a, opts[i]) == 0) return true;
  }
  return false;
}

bool tmt_argv_has_no_config(int argc, char **argv) {
  int i = 1;
  if (i < argc &&
      (strcmp(argv[i], "analyze") == 0 || strcmp(argv[i], "list") == 0 ||
       strcmp(argv[i], "explain") == 0 ||
       strcmp(argv[i], "version") == 0 || strcmp(argv[i], "help") == 0)) {
    i++;
  }
  for (; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--no-config") == 0) return true;
    if (option_takes_value(a) && i + 1 < argc) {
      i++;
    }
  }
  return false;
}

bool tmt_config_parse_args(tmt_config *cfg, int argc, char **argv, char *err, size_t err_cap) {
  int i = 1;
  if (i < argc) {
    if (strcmp(argv[i], "analyze") == 0) {
      i++;
    } else if (strcmp(argv[i], "list") == 0) {
      cfg->cmd_list = true;
      i++;
    } else if (strcmp(argv[i], "explain") == 0) {
      cfg->cmd_explain = true;
      i++;
    } else if (strcmp(argv[i], "version") == 0) {
      cfg->cmd_version = true;
      return true;
    } else if (strcmp(argv[i], "help") == 0) {
      cfg->cmd_help = true;
      return true;
    }
  }

  for (; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      cfg->cmd_help = true;
      return true;
    } else if (strcmp(a, "-V") == 0 || strcmp(a, "--version") == 0) {
      cfg->cmd_version = true;
      return true;
    } else if (strcmp(a, "--list") == 0) {
      cfg->cmd_list = true;
    } else if (strcmp(a, "--list-rules") == 0) {
      cfg->cmd_list_rules = true;
      return true;
    } else if (strcmp(a, "--proof-only") == 0) {
      cfg->proof_only = true;
    } else if (strcmp(a, "--no-config") == 0) {
      cfg->no_config = true;
    } else if (strcmp(a, "--audit-ignores") == 0) {
      cfg->audit_ignores = true;
    } else if (strcmp(a, "--clean-created") == 0) {
      cfg->clean_created = true;
    } else if (strcmp(a, "--markdown-summary") == 0) {
      cfg->markdown_summary = true;
    } else if (strcmp(a, "--test-timeout-as-killed") == 0) {
      cfg->test_timeout_as_killed = true;
    } else if (strcmp(a, "--sanity-check-test-cmd") == 0) {
      cfg->sanity_check_test_cmd = true;
    } else if (strcmp(a, "--pal-equivalence") == 0) {
      cfg->pal_equivalence = true;
    } else if (strcmp(a, "--fast-fn") == 0) {
      cfg->fast_fn = true;
    } else if (strcmp(a, "--no-fast-stage") == 0) {
      cfg->no_fast_stage = true;
    } else if (strcmp(a, "--include-specs") == 0) {
      cfg->include_specs = true;
    } else if (strcmp(a, "--fail-on-gaps") == 0) {
      cfg->fail_on_gaps = true;
    } else if (strcmp(a, "--no-fail-on-gaps") == 0) {
      cfg->fail_on_gaps = false;
    } else if (strcmp(a, "--fail-on-spec-gaps") == 0) {
      cfg->fail_on_spec_gaps = true;
    } else if (strcmp(a, "--fail-on-timeout") == 0) {
      cfg->fail_on_timeout = true;
    } else if (strcmp(a, "--min-completion-rate") == 0 && i + 1 < argc) {
      const char *val = argv[++i];
      if (!isdigit((unsigned char)val[0])) {
        snprintf(err, err_cap, "invalid --min-completion-rate '%s' (expected integer 0..100)", val);
        return false;
      }
      char *end = NULL;
      unsigned long pct = strtoul(val, &end, 10);
      if (!end || *end != '\0' || pct > 100UL) {
        snprintf(err, err_cap, "invalid --min-completion-rate '%s' (expected 0..100)", val);
        return false;
      }
      cfg->min_completion_rate = (uint32_t)pct;
      cfg->has_min_completion_rate = true;
    } else if (strcmp(a, "--require-candidates") == 0) {
      cfg->require_candidates = true;
    } else if (strcmp(a, "--check-dependents") == 0) {
      cfg->check_dependents = true;
    } else if (strcmp(a, "--retest") == 0) {
      cfg->retest = true;
    } else if (strcmp(a, "--report-only") == 0) {
      cfg->report_only = true;
    } else if (strcmp(a, "--replace-baseline") == 0) {
      cfg->replace_baseline = true;
    } else if (strcmp(a, "--checkpoint-input") == 0 && i + 1 < argc) {
      if (cfg->checkpoint_input_count < TMT_MAX_CHECKPOINT_INPUTS) {
        snprintf(cfg->checkpoint_inputs[cfg->checkpoint_input_count++], TMT_MAX_PATH, "%s", argv[++i]);
      } else {
        snprintf(err, err_cap, "too many --checkpoint-input paths (max %d)", TMT_MAX_CHECKPOINT_INPUTS);
        return false;
      }
    } else if (strcmp(a, "--checkpoint-env") == 0 && i + 1 < argc) {
      const char *k = argv[++i];
      if (!valid_env_key_name(k)) {
        snprintf(err, err_cap,
                 "invalid --checkpoint-env key (expected variable name without '=', whitespace, or control characters)");
        return false;
      }
      if (cfg->checkpoint_env_count < TMT_MAX_CHECKPOINT_ENVS) {
        snprintf(cfg->checkpoint_envs[cfg->checkpoint_env_count++], 128, "%s", k);
      } else {
        snprintf(err, err_cap, "too many --checkpoint-env keys (max %d)", TMT_MAX_CHECKPOINT_ENVS);
        return false;
      }
    } else if (strcmp(a, "--undo-changes") == 0) {
      snprintf(err, err_cap, "--undo-changes is not implemented; remove the flag");
      return false;
    } else if (strcmp(a, "-q") == 0 || strcmp(a, "--quiet") == 0) {
      cfg->quiet = true;
    } else if (strcmp(a, "--verbose") == 0) {
      cfg->verbose = true;
    } else if (strcmp(a, "--from") == 0 && i + 1 < argc) {
      const char *val = argv[++i];
      if (strlen(val) >= sizeof(cfg->explain_from)) {
        snprintf(err, err_cap, "--from path exceeds maximum length (%zu bytes)",
                 sizeof(cfg->explain_from) - 1);
        return false;
      }
      snprintf(cfg->explain_from, sizeof(cfg->explain_from), "%s", val);
    } else if (strcmp(a, "--fstar") == 0 && i + 1 < argc) {
      snprintf(cfg->fstar_exe, sizeof(cfg->fstar_exe), "%s", argv[++i]);
    } else if (strcmp(a, "--krml") == 0 && i + 1 < argc) {
      snprintf(cfg->krml_exe, sizeof(cfg->krml_exe), "%s", argv[++i]);
    } else if ((strcmp(a, "-I") == 0 || strcmp(a, "--include") == 0) && i + 1 < argc) {
      if (cfg->include_count < TMT_MAX_INCLUDES) {
        snprintf(cfg->includes[cfg->include_count++], TMT_MAX_PATH, "%s", argv[++i]);
      } else {
        snprintf(err, err_cap, "too many %s directories (max %d, including the project config)", a, TMT_MAX_INCLUDES);
        return false;
      }
    } else if (strcmp(a, "--cache-dir") == 0 && i + 1 < argc) {
      snprintf(cfg->cache_dir, sizeof(cfg->cache_dir), "%s", argv[++i]);
    } else if (strcmp(a, "--fstar-args") == 0 && i + 1 < argc) {
      snprintf(cfg->fstar_args, sizeof(cfg->fstar_args), "%s", argv[++i]);
    } else if (strcmp(a, "--test-cmd") == 0 && i + 1 < argc) {
      snprintf(cfg->test_cmd, sizeof(cfg->test_cmd), "%s", argv[++i]);
    } else if (strcmp(a, "--test-mode") == 0 && i + 1 < argc) {
      if (!parse_test_mode(cfg, argv[++i])) {
        snprintf(err, err_cap, "unknown --test-mode '%s' (expected auto|isolated|mutant-file)", argv[i]);
        return false;
      }
    } else if (strcmp(a, "--after-abnormal-exit") == 0 && i + 1 < argc) {
      snprintf(cfg->after_abnormal_exit, sizeof(cfg->after_abnormal_exit), "%s", argv[++i]);
    } else if (strcmp(a, "--after-failed-trial") == 0 && i + 1 < argc) {
      snprintf(cfg->after_failed_trial, sizeof(cfg->after_failed_trial), "%s", argv[++i]);
    } else if (strcmp(a, "--c-file") == 0 && i + 1 < argc) {
      snprintf(cfg->c_file, sizeof(cfg->c_file), "%s", argv[++i]);
    } else if (strcmp(a, "--c-test-cmd") == 0 && i + 1 < argc) {
      snprintf(cfg->c_test_cmd, sizeof(cfg->c_test_cmd), "%s", argv[++i]);
    } else if ((strcmp(a, "--z3rlimit") == 0 || strcmp(a, "--timeout") == 0 ||
                strcmp(a, "-j") == 0 || strcmp(a, "--concurrency") == 0) && i + 1 < argc) {
      char *val = argv[++i];
      bool is_timeout = strcmp(a, "--timeout") == 0;
      uint32_t high = is_timeout ? 86400U : UINT32_MAX;
      TmtPulseConfig_bounded_uint n = TmtPulseConfig_read_arg((uint8_t *)val, (uint32_t)strlen(val), 0, high);
      if (!n.in_range) {
        snprintf(err, err_cap, "invalid %s '%s' (expected integer 0..%u)", a, val, (unsigned)high);
        return false;
      }
      if (is_timeout) {
        cfg->timeout_sec = n.value;
        cfg->timeout_explicit = true;
      } else if (strcmp(a, "--z3rlimit") == 0) {
        cfg->z3rlimit = n.value;
      } else {
        cfg->concurrency = n.value > 0 ? n.value : 1;
      }
    } else if (strcmp(a, "--baseline-timeout") == 0 && i + 1 < argc) {
      const char *val = argv[++i];
      if (!isdigit((unsigned char)val[0])) {
        snprintf(err, err_cap, "invalid --baseline-timeout '%s' (expected positive integer seconds)", val);
        return false;
      }
      char *end = NULL;
      unsigned long sec = strtoul(val, &end, 10);
      if (!end || *end != '\0' || sec == 0UL || sec > 86400UL) {
        snprintf(err, err_cap, "invalid --baseline-timeout '%s' (expected 1..86400 seconds)", val);
        return false;
      }
      cfg->baseline_timeout_sec = (uint32_t)sec;
    } else if (strcmp(a, "--kill-grace") == 0 && i + 1 < argc) {
      const char *val = argv[++i];
      if (!isdigit((unsigned char)val[0])) {
        snprintf(err, err_cap, "invalid --kill-grace '%s' (expected non-negative integer seconds)", val);
        return false;
      }
      char *end = NULL;
      unsigned long sec = strtoul(val, &end, 10);
      if (!end || *end != '\0' || sec > 3600UL) {
        snprintf(err, err_cap, "invalid --kill-grace '%s' (expected 0..3600 seconds)", val);
        return false;
      }
      cfg->kill_grace_sec = (uint32_t)sec;
    } else if (strcmp(a, "--exclude") == 0 && i + 1 < argc) {
      if (cfg->exclude_pattern_count < TMT_MAX_EXCLUDES) {
        snprintf(cfg->exclude_patterns[cfg->exclude_pattern_count++], TMT_MAX_PATH, "%s", argv[++i]);
      } else {
        snprintf(err, err_cap, "too many --exclude patterns (max %d)", TMT_MAX_EXCLUDES);
        return false;
      }
    } else if (strcmp(a, "--checkpoint-reset-on-mismatch") == 0) {
      cfg->checkpoint_reset_on_mismatch = true;
    } else if (strcmp(a, "--mutators") == 0 && i + 1 < argc) {
      const char *m = argv[++i];
      if (strcmp(m, "full") == 0) cfg->full_mutators = true;
      else if (strcmp(m, "targeted") == 0) cfg->full_mutators = false;
      else {
        snprintf(err, err_cap, "unknown --mutators '%s' (expected targeted|full)", m);
        return false;
      }
    } else if (strcmp(a, "--profile") == 0 && i + 1 < argc) {
      const char *prof = argv[++i];
      if (strcmp(prof, "logic") == 0) {
        if (cfg->exclude_rule_count + 2 <= TMT_MAX_RULES) {
          snprintf(cfg->exclude_rules[cfg->exclude_rule_count++], 64, "int-literal-threshold/v1");
          snprintf(cfg->exclude_rules[cfg->exclude_rule_count++], 64, "int-literal-zero/v1");
        }
      } else if (strcmp(prof, "all") != 0) {
        snprintf(err, err_cap, "unknown --profile '%s' (expected all|logic)", prof);
        return false;
      }
    } else if (strcmp(a, "--fn") == 0 && i + 1 < argc) {
      if (cfg->fn_filter_count < 32) {
        snprintf(cfg->fn_filters[cfg->fn_filter_count++], 128, "%s", argv[++i]);
      } else {
        snprintf(err, err_cap, "too many --fn filters (max 32)");
        return false;
      }
    } else if (strncmp(a, "-j", 2) == 0 && a[2] && strspn(a + 2, "0123456789") == strlen(a + 2)) {
      errno = 0;
      unsigned long long workers = strtoull(a + 2, NULL, 10);
      if (workers > UINT32_MAX || errno == ERANGE) {
        snprintf(err, err_cap, "worker count out of range: %s", a);
        return false;
      }
      cfg->concurrency = workers ? (uint32_t)workers : 1;
    } else if (strcmp(a, "--since") == 0 && i + 1 < argc) {
      snprintf(cfg->since_rev, sizeof(cfg->since_rev), "%s", argv[++i]);
    } else if ((strcmp(a, "--baseline") == 0 || strcmp(a, "--baseline-in") == 0) && i + 1 < argc) {
      snprintf(cfg->baseline_in, sizeof(cfg->baseline_in), "%s", argv[++i]);
    } else if (strcmp(a, "--write-baseline") == 0 && i + 1 < argc) {
      snprintf(cfg->baseline_out, sizeof(cfg->baseline_out), "%s", argv[++i]);
    } else if (strcmp(a, "--checkpoint") == 0 && i + 1 < argc) {
      snprintf(cfg->checkpoint_path, sizeof(cfg->checkpoint_path), "%s", argv[++i]);
    } else if (strcmp(a, "--skip-killed-from") == 0 && i + 1 < argc) {
      if (cfg->skip_killed_from_count < TMT_MAX_PRIOR_REPORTS) {
        snprintf(cfg->skip_killed_from[cfg->skip_killed_from_count++], TMT_MAX_PATH, "%s", argv[++i]);
      } else {
        snprintf(err, err_cap, "too many --skip-killed-from paths (max %d)", TMT_MAX_PRIOR_REPORTS);
        return false;
      }
    } else if (strcmp(a, "--sample-prior-killed") == 0 && i + 1 < argc) {
      const char *val = argv[++i];
      if (!isdigit((unsigned char)val[0])) {
        snprintf(err, err_cap, "invalid --sample-prior-killed '%s' (expected non-negative integer)", val);
        return false;
      }
      char *end = NULL;
      unsigned long n = strtoul(val, &end, 10);
      if (!end || *end != '\0' || n > 1000000UL) {
        snprintf(err, err_cap, "invalid --sample-prior-killed '%s' (expected 0..1000000)", val);
        return false;
      }
      cfg->sample_prior_killed = (uint32_t)n;
    } else if (strcmp(a, "--exclude-rule") == 0 && i + 1 < argc) {
      const char *rname = argv[++i];
      if (!tmt_is_valid_rule_name(rname)) {
        const char *sugg = tmt_suggest_rule_name(rname);
        if (sugg) {
          snprintf(err, err_cap, "unknown rule '%s'. Did you mean '%s'? (run --list-rules to see valid rules)", rname, sugg);
        } else {
          snprintf(err, err_cap, "unknown rule '%s' (run --list-rules to see valid rules)", rname);
        }
        return false;
      }
      if (cfg->exclude_rule_count < TMT_MAX_RULES) {
        snprintf(cfg->exclude_rules[cfg->exclude_rule_count++], 64, "%s", rname);
      }
    } else if (strcmp(a, "--only-rule") == 0 && i + 1 < argc) {
      const char *rname = argv[++i];
      if (!tmt_is_valid_rule_name(rname)) {
        const char *sugg = tmt_suggest_rule_name(rname);
        if (sugg) {
          snprintf(err, err_cap, "unknown rule '%s'. Did you mean '%s'? (run --list-rules to see valid rules)", rname, sugg);
        } else {
          snprintf(err, err_cap, "unknown rule '%s' (run --list-rules to see valid rules)", rname);
        }
        return false;
      }
      if (cfg->only_rule_count < TMT_MAX_RULES) {
        snprintf(cfg->only_rules[cfg->only_rule_count++], 64, "%s", rname);
      }
    } else if (strcmp(a, "--lines") == 0 && i + 1 < argc) {
      if (cfg->line_filter_count >= TMT_MAX_LINE_FILTERS ||
          !parse_line_filter(argv[++i], &cfg->line_filters[cfg->line_filter_count])) {
        snprintf(err, err_cap, "invalid --lines value (expected FILE:START or FILE:START-END)");
        return false;
      }
      cfg->line_filters[cfg->line_filter_count].is_explicit = true;
      cfg->line_filter_count++;
      cfg->has_line_scope = true;
    } else if (strcmp(a, "--shard") == 0 && i + 1 < argc) {
      char *s = argv[++i];
      char *slash = strchr(s, '/');
      if (!slash) {
        snprintf(err, err_cap, "invalid --shard value '%s' (expected INDEX/TOTAL)", s);
        return false;
      }
      TmtPulseConfig_bounded_uint index = TmtPulseConfig_read_arg(
        (uint8_t *)s, (uint32_t)(slash - s), 0, INT32_MAX);
      TmtPulseConfig_bounded_uint total = TmtPulseConfig_read_arg(
        (uint8_t *)slash + 1, (uint32_t)strlen(slash + 1), 1, INT32_MAX);
      if (!index.in_range || !total.in_range || index.value >= total.value) {
        snprintf(err, err_cap, "invalid --shard range '%s'", s);
        return false;
      }
      cfg->shard_index = (int32_t)index.value;
      cfg->shard_total = (int32_t)total.value;
    } else if (strcmp(a, "--format") == 0 && i + 1 < argc) {
      const char *f = argv[++i];
      if (strcmp(f, "text") == 0) cfg->format = TMT_FMT_TEXT;
      else if (strcmp(f, "json") == 0) cfg->format = TMT_FMT_JSON;
      else if (strcmp(f, "jsonl") == 0) cfg->format = TMT_FMT_JSONL;
      else if (strcmp(f, "sarif") == 0) cfg->format = TMT_FMT_SARIF;
      else if (strcmp(f, "markdown") == 0) cfg->format = TMT_FMT_MARKDOWN;
      else {
        snprintf(err, err_cap, "unknown --format '%s' (expected text|json|jsonl|sarif|markdown)", f);
        return false;
      }
    } else if (a[0] == '-') {
      if (strncmp(a, "--checkpoint-env=", 17) == 0) {
        snprintf(err, err_cap,
                 "option '--checkpoint-env' requires a separate argument (use '--checkpoint-env KEY', without '=VALUE')");
      } else if (option_takes_value(a)) {
        snprintf(err, err_cap, "option '%s' requires a value", a);
      } else {
        const char *sugg = tmt_suggest_option_name(a);
        if (sugg) {
          snprintf(err, err_cap, "unknown option '%s'. Did you mean '%s'?", a, sugg);
        } else {
          snprintf(err, err_cap, "unknown option '%s'", a);
        }
      }
      return false;
    } else {
      if (cfg->cmd_explain && !cfg->explain_query[0]) {
        if (strlen(a) >= sizeof(cfg->explain_query)) {
          snprintf(err, err_cap, "explain query exceeds maximum length (%zu bytes)",
                   sizeof(cfg->explain_query) - 1);
          return false;
        }
        snprintf(cfg->explain_query, sizeof(cfg->explain_query), "%s", a);
      } else if (cfg->target_count >= TMT_MAX_FILES) {
        snprintf(err, err_cap, "too many targets (max %d)", TMT_MAX_FILES);
        return false;
      } else {
        snprintf(cfg->targets[cfg->target_count++], TMT_MAX_PATH, "%s", a);
      }
    }
  }
  if (cfg->report_only && cfg->sample_prior_killed > 0) {
    snprintf(err, err_cap, "--sample-prior-killed cannot be combined with --report-only");
    return false;
  }
  return true;
}

void tmt_config_autodiscover(tmt_config *cfg) {
  if (!cfg->fstar_exe[0]) {
    const char *env = getenv("FSTAR_EXE");
    if (env && env[0]) {
      snprintf(cfg->fstar_exe, sizeof(cfg->fstar_exe), "%s", env);
    } else if (tmt_file_exists("docs.local/toolchains/fstar/bin/fstar.exe")) {
      snprintf(cfg->fstar_exe, sizeof(cfg->fstar_exe), "docs.local/toolchains/fstar/bin/fstar.exe");
    } else {
      snprintf(cfg->fstar_exe, sizeof(cfg->fstar_exe), "fstar.exe");
    }
  }
  if (!cfg->krml_exe[0]) {
    const char *env = getenv("KARAMEL_EXE");
    if (env && env[0]) {
      snprintf(cfg->krml_exe, sizeof(cfg->krml_exe), "%s", env);
    } else if (tmt_file_exists("docs.local/toolchains/fstar/bin/krml")) {
      snprintf(cfg->krml_exe, sizeof(cfg->krml_exe), "docs.local/toolchains/fstar/bin/krml");
    } else {
      snprintf(cfg->krml_exe, sizeof(cfg->krml_exe), "krml");
    }
  }
  if (cfg->format == TMT_FMT_AUTO) {
    if (cfg->markdown_summary && !cfg->cmd_explain) {
      cfg->format = TMT_FMT_MARKDOWN;
    } else if (cfg->cmd_explain) {
      cfg->format = TMT_FMT_TEXT;
    } else {
#ifdef _WIN32
      cfg->format = _isatty(_fileno(stdout)) ? TMT_FMT_TEXT : TMT_FMT_JSON;
#else
      cfg->format = isatty(STDOUT_FILENO) ? TMT_FMT_TEXT : TMT_FMT_JSON;
#endif
    }
  }
}

void tmt_print_help(FILE *out) {
  fprintf(out,
    "targeted-mutation-fstar %s - Verified F* & Pulse targeted mutation testing\n\n"
    "Usage:\n"
    "  targeted-mutation-fstar [analyze|list] [OPTIONS] [FILES_OR_DIRS...]\n"
    "  targeted-mutation-fstar explain <ID|FILE:LINE[:COL]> [--from REPORT.json] [--format text|json|markdown]\n\n"
    "Options:\n"
    "  --fstar PATH            Path to fstar.exe (default: $FSTAR_EXE or auto-discover)\n"
    "  --krml PATH             Path to krml (default: $KARAMEL_EXE or auto-discover)\n"
    "  -I, --include DIR       Add F* include directory (repeatable)\n"
    "  --cache-dir DIR         Reuse prebuilt .checked files (must be readable and non-empty)\n"
    "                          Skips F* baseline verification and timeout auto-scaling\n"
    "  --fstar-args ARGS       Extra flags for fstar.exe (e.g. \"--warn_error -288\")\n"
    "  --z3rlimit N            Z3 rlimit for baseline verification and mutant trials (default: 20)\n"
    "  --timeout SEC           Per-trial timeout in seconds (default: auto >= 30s / 2x baseline)\n"
    "  --baseline-timeout SEC  Baseline verification / --test-cmd timeout in seconds (default: 6x/2x --timeout)\n"
    "  --kill-grace SEC        Grace period after SIGTERM before SIGKILL on timeout (POSIX; default: 2)\n"
    "  -j N, -jN, --concurrency N Parallel workers (default: auto CPU cores, capped at 8)\n"
    "  --pal-equivalence       Report possible runtime-equivalent mutants in PAL-generated Pulse\n"
    "  --sanity-check-test-cmd Require Layer 2 to reject a deliberately invalid baseline source\n"
    "  --test-mode MODE        Layer 2 workspace: auto (default), isolated, or mutant-file\n"
    "  --proof-only            Layer 1 only (F* proof oracle; skip Layer 2 tests)\n"
    "  --no-config             Ignore project targeted-mutation-fstar.json config file\n"
    "  --audit-ignores         Evaluate tmt:ignore candidates and warn if they hide killable mutations\n"
    "  --clean-created         Remove newly created working-tree files left by tests/tools on exit\n"
    "  --fast-fn               Use F* --admit_except Module.fn for faster large-file trials\n"
    "  --check-dependents      Re-verify dependent local modules when a mutant survives its own module\n"
    "  --test-cmd CMD          Layer 2 shell command to test PROOF_SURVIVED mutants\n"
    "  --test-timeout-as-killed Treat Layer 2 --test-cmd timeouts as test-killed SPEC GAP (not Layer 1 F* timeouts)\n"
    "  --after-abnormal-exit CMD Cleanup hook run when a trial times out or exits by signal\n"
    "  --after-failed-trial CMD  Reset hook run after a failed/timed-out/crashed Layer 2 --test-cmd trial\n"
    "  --c-file PATH           Layer 2 KaRaMeL-extracted C file for operand tracing\n"
    "  --c-test-cmd CMD        Command running C test binary for operand tracing\n"
    "  --include-specs         Also mutate specification/proof regions\n"
    "  --mutators targeted|full Mutation profile: targeted (12 rules, default) or full (18 rules)\n"
    "  --profile all|logic     Rule profile (`logic` skips literal-threshold/zero noise)\n"
    "  --fn NAME               Restrict to enclosing top-level fn/let name (repeatable; errors if missing)\n"
    "  --lines FILE:S[-E]      Restrict to line range (repeatable; errors if file/line out of range)\n"
    "  --since REV             Restrict to lines changed since Git revision\n"
    "  --exclude PATTERN       Exclude files matching glob (*, ?, **) from mutation (repeatable)\n"
    "  --exclude-rule RULE     Exclude mutation rule (repeatable; see --list-rules)\n"
    "  --only-rule RULE        Run only specified mutation rule (repeatable)\n"
    "  --list-rules            Print all supported mutation rule names\n"
    "  --shard IDX/TOTAL       Run only shard IDX of TOTAL\n"
    "  --list                  List extracted candidates without running F*\n"
    "  --format FMT            Output format: analyze supports text|json|jsonl|sarif|markdown; list supports text|json|jsonl|markdown\n"
    "  --markdown-summary      Compact PR-ready Markdown output using collapsible <details> sections\n"
    "  --from FILE             JSON report file for 'explain' (default: read from stdin when piped)\n"
    "  --baseline FILE         Suppress findings recorded in baseline JSON (alias: --baseline-in)\n"
    "  --write-baseline FILE   Write gap findings (preserves reasons & merges out-of-scope entries in filtered runs)\n"
    "  --replace-baseline      Replace entire baseline file on --write-baseline even for filtered scopes\n"
    "  --checkpoint FILE       JSONL checkpoint for crash-safe resume\n"
    "  --checkpoint-input PATH Extra file to include in checkpoint fingerprint (repeatable)\n"
    "  --checkpoint-env KEY    Environment variable name to hash into checkpoint fingerprint (repeatable)\n"
    "  --checkpoint-reset-on-mismatch  Reset stale checkpoint file when context fingerprint changes\n"
    "  --skip-killed-from FILE Skip mutants already killed in a prior JSON report (repeatable)\n"
    "  --sample-prior-killed N Deterministically re-run N prior-killed mutants (bypasses prior & checkpoint)\n"
    "  --retest                Reuse Layer 1 proof verdicts from checkpoint and re-run Layer 2 tests\n"
    "  --report-only           Emit report directly from --checkpoint without running F* or Layer 2\n"
    "  --fail-on-gaps          Exit 2 when any surviving/input/assertion/spec gap remains (default)\n"
    "  --no-fail-on-gaps       Report remaining gaps without failing\n"
    "  --fail-on-spec-gaps     Exit 2 when any SPEC GAP remains, even with --no-fail-on-gaps\n"
    "  --fail-on-timeout       Exit 3 when any mutant trial times out\n"
    "  --min-completion-rate N Exit 3 when non-ignored completion rate is below N%% (0..100)\n"
    "  --require-candidates    Exit 1 when zero mutation candidates are selected\n"
    "  -q, --quiet             Suppress progress output on stderr\n"
    "  --verbose               Show baseline-suppressed and individual unreached items in text/markdown output\n"
    "  -V, --version           Print version\n"
    "  -h, --help              Print this help\n\n"
    "Exit codes (highest precedence first):\n"
    "  128+N  Interrupted by signal N\n"
    "  1      Usage, configuration, baseline, or tool error\n"
    "  3      Incomplete: a trial could not be evaluated, or a timeout/completion gate failed\n"
    "  2      Unsuppressed gaps remain\n"
    "  0      No failing gate\n\n"
    "Rules:\n"
    "  mach-cmp-boundary/v1, infix-cmp-boundary/v1, equality-negation/v1,\n"
    "  boolean-op-swap/v1, boolean-literal-flip/v1, mach-arith-swap/v1,\n"
    "  int-literal-threshold/v1, bitwise-op-swap/v1\n",
    TMT_VERSION);
}

bool tmt_fn_selected(const tmt_config *cfg, const char *fn_name) {
  if (cfg->fn_filter_count == 0) return true;
  if (!fn_name || !fn_name[0]) return false;
  for (uint32_t i = 0; i < cfg->fn_filter_count; i++) {
    if (strcmp(cfg->fn_filters[i], fn_name) == 0) return true;
  }
  return false;
}

bool tmt_rule_selected(const tmt_config *cfg, uint32_t rule_id) {
  const char *name = tmt_rule_name(rule_id);
  if (cfg->only_rule_count > 0) {
    bool found = false;
    for (uint32_t i = 0; i < cfg->only_rule_count; i++) {
      if (strcmp(cfg->only_rules[i], name) == 0) { found = true; break; }
    }
    if (!found) return false;
  }
  for (uint32_t i = 0; i < cfg->exclude_rule_count; i++) {
    if (strcmp(cfg->exclude_rules[i], name) == 0) return false;
  }
  return true;
}

bool tmt_line_selected(const tmt_config *cfg, const char *file, uint32_t line) {
  if (!cfg->has_line_scope && cfg->line_filter_count == 0) return true;
  if (cfg->line_filter_count == 0) return false;
  for (uint32_t i = 0; i < cfg->line_filter_count; i++) {
    const tmt_line_filter *lf = &cfg->line_filters[i];
    if ((tmt_line_file_matches(file, lf->file) || (lf->key[0] && !strcmp(file, lf->key))) && line >= lf->start_line && line <= lf->end_line) return true;
  }
  return false;
}

static bool glob_match_rec(const char *p, const char *s, int *steps) {
  if ((*steps)++ > 10000) return false;
  while (*p) {
    if (p[0] == '*' && p[1] == '*') {
      while (p[0] == '*') p++;
      if (*p == '/') {
        /* double-star slash matches zero or more directories */
        if (glob_match_rec(p + 1, s, steps)) return true;
        while (*s) {
          if (*s == '/' && glob_match_rec(p + 1, s + 1, steps)) return true;
          s++;
        }
        return false;
      }
      if (!*p) return true;
      for (;;) {
        if (glob_match_rec(p, s, steps)) return true;
        if (!*s) return false;
        s++;
      }
    }
    if (*p == '*') {
      while (*p == '*') p++;
      for (;;) {
        if (glob_match_rec(p, s, steps)) return true;
        if (!*s || *s == '/') return false;
        s++;
      }
    }
    if (*p == '?') {
      if (!*s || *s == '/') return false;
      p++; s++;
      continue;
    }
    if (*p != *s) return false;
    p++; s++;
  }
  return *s == '\0';
}

bool tmt_glob_match(const char *pattern, const char *str) {
  if (!pattern || !str) return false;
  int steps = 0;
  return glob_match_rec(pattern, str, &steps);
}

static bool resolve_existing_literal_exclude(const tmt_config *cfg, const char *pat,
                                             char *resolved_out, size_t resolved_cap,
                                             bool *is_dir_out) {
  if (!pat || !pat[0]) return false;
  struct stat st;
  if (stat(pat, &st) == 0) {
    if (is_dir_out) *is_dir_out = S_ISDIR(st.st_mode) != 0;
    snprintf(resolved_out, resolved_cap, "%s", pat);
    return true;
  }
  if (cfg && cfg->work_root[0] && pat[0] != '/' && pat[0] != '\\') {
    char joined[TMT_MAX_PATH];
    int n = snprintf(joined, sizeof(joined), "%s/%s", cfg->work_root, pat);
    if (n > 0 && (size_t)n < sizeof(joined) && stat(joined, &st) == 0) {
      if (is_dir_out) *is_dir_out = S_ISDIR(st.st_mode) != 0;
      snprintf(resolved_out, resolved_cap, "%s", joined);
      return true;
    }
  }
  return false;
}

static bool path_matches_literal(const char *candidate, const char *literal, bool is_dir) {
  if (!candidate || !candidate[0] || !literal || !literal[0]) return false;
#ifdef _WIN32
  if (_stricmp(candidate, literal) == 0) return true;
  if (is_dir) {
    size_t ll = strlen(literal);
    if (_strnicmp(candidate, literal, ll) == 0 && candidate[ll] == '/') return true;
  }
#else
  if (strcmp(candidate, literal) == 0) return true;
  if (is_dir) {
    size_t ll = strlen(literal);
    if (strncmp(candidate, literal, ll) == 0 && candidate[ll] == '/') return true;
  }
#endif
  return false;
}

bool tmt_path_excluded(const tmt_config *cfg, const char *raw_path, const char *canonical_path) {
  if (!cfg || cfg->exclude_pattern_count == 0) return false;
  char canon_norm[TMT_MAX_PATH];
  char raw_norm[TMT_MAX_PATH];
  snprintf(canon_norm, sizeof(canon_norm), "%s",
           (canonical_path && canonical_path[0]) ? canonical_path : (raw_path ? raw_path : ""));
  snprintf(raw_norm, sizeof(raw_norm), "%s", raw_path ? raw_path : "");
#ifdef _WIN32
  for (char *p = canon_norm; *p; p++) { if (*p == '\\') *p = '/'; }
  for (char *p = raw_norm; *p; p++) { if (*p == '\\') *p = '/'; }
#endif

  const char *base = strrchr(canon_norm, '/');
  base = base ? base + 1 : canon_norm;
  for (uint32_t i = 0; i < cfg->exclude_pattern_count; i++) {
    if (!cfg->exclude_patterns[i][0]) continue;
    const char *raw_pat = cfg->exclude_patterns[i];
    bool has_path_or_glob = (strchr(raw_pat, '/') != NULL || strchr(raw_pat, '\\') != NULL ||
                             strchr(raw_pat, '*') != NULL || strchr(raw_pat, '?') != NULL);
    char existing_path[TMT_MAX_PATH];
    bool is_dir = false;
    if ((has_path_or_glob || tmt_file_exists(raw_pat)) &&
        resolve_existing_literal_exclude(cfg, raw_pat,
                                         existing_path, sizeof(existing_path), &is_dir)) {
      char lit_canon[TMT_MAX_PATH];
      tmt_normalize_display_path(cfg->work_root, existing_path, lit_canon, sizeof(lit_canon));
      char lit_raw[TMT_MAX_PATH];
      snprintf(lit_raw, sizeof(lit_raw), "%s", cfg->exclude_patterns[i]);
#ifdef _WIN32
      for (char *p = lit_canon; *p; p++) { if (*p == '\\') *p = '/'; }
      for (char *p = lit_raw; *p; p++) { if (*p == '\\') *p = '/'; }
#endif
      size_t ll = strlen(lit_canon);
      while (ll > 1 && lit_canon[ll - 1] == '/') lit_canon[--ll] = '\0';
      size_t rl = strlen(lit_raw);
      while (rl > 1 && lit_raw[rl - 1] == '/') lit_raw[--rl] = '\0';

      if (path_matches_literal(canon_norm, lit_canon, is_dir) ||
          path_matches_literal(raw_norm, lit_raw, is_dir) ||
          path_matches_literal(raw_norm, lit_canon, is_dir)) {
        return true;
      }
      if (has_path_or_glob) continue;
    }
    char pat[TMT_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s", cfg->exclude_patterns[i]);
    for (char *p = pat; *p; p++) { if (*p == '\\') *p = '/'; }
    char glob_canon[TMT_MAX_PATH];
    char glob_raw[TMT_MAX_PATH];
    snprintf(glob_canon, sizeof(glob_canon), "%s", canon_norm);
    snprintf(glob_raw, sizeof(glob_raw), "%s", raw_norm);
    for (char *p = glob_canon; *p; p++) { if (*p == '\\') *p = '/'; }
    for (char *p = glob_raw; *p; p++) { if (*p == '\\') *p = '/'; }
    if (tmt_glob_match(pat, glob_canon)) return true;
    if (glob_raw[0] && tmt_glob_match(pat, glob_raw)) return true;
    if (strchr(pat, '/') == NULL && tmt_glob_match(pat, base)) return true;
  }
  return false;
}

static bool valid_git_rev(const char *rev) {
  if (!rev || !rev[0] || rev[0] == '-') return false;
  for (const char *p = rev; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (c <= 0x20 || c == 0x7f || c == ';' || c == '|' || c == '&' ||
        c == '$' || c == '`' || c == '(' || c == ')' || c == '<' || c == '>' ||
        c == '\\' || c == '%' || c == '"' || c == '\'' ||
        c == '*' || c == '?' || c == '[' || c == ']') {
      return false;
    }
  }
  return true;
}

static bool parse_git_diff_plus_header(const char *line, char *out, size_t cap, bool *is_devnull) {
  if (is_devnull) *is_devnull = false;
  if (strncmp(line, "+++ ", 4) != 0) return false;
  const char *p = line + 4;
  if (strncmp(p, "/dev/null", 9) == 0 && (p[9] == '\0' || p[9] == '\n' || p[9] == '\r' || p[9] == '\t')) {
    if (is_devnull) *is_devnull = true;
    out[0] = '\0';
    return true;
  }
  if (*p == '"') {
    /* Git C-quoted path: "b/..." (may occur when path contains tabs/quotes/control chars) */
    p++;
    char raw[TMT_MAX_PATH];
    size_t ri = 0;
    while (*p && *p != '"' && ri + 1 < sizeof(raw)) {
      if (*p == '\\' && p[1]) {
        p++;
        if (*p >= '0' && *p <= '7' && p[1] >= '0' && p[1] <= '7' && p[2] >= '0' && p[2] <= '7') {
          unsigned val = (unsigned)((p[0] - '0') * 64 + (p[1] - '0') * 8 + (p[2] - '0'));
          raw[ri++] = (char)val;
          p += 3;
        } else {
          switch (*p) {
            case 't': raw[ri++] = '\t'; break;
            case 'n': raw[ri++] = '\n'; break;
            case 'r': raw[ri++] = '\r'; break;
            case '\\': raw[ri++] = '\\'; break;
            case '"': raw[ri++] = '"'; break;
            default: raw[ri++] = *p; break;
          }
          p++;
        }
      } else {
        raw[ri++] = *p++;
      }
    }
    raw[ri] = '\0';
    if (*p != '"' || strncmp(raw, "b/", 2) != 0) return false;
    snprintf(out, cap, "%s", raw + 2);
    return out[0] != '\0';
  }
  if (strncmp(p, "b/", 2) != 0) return false;
  p += 2;
  size_t n = strlen(p);
  while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == '\t')) n--;
  if (n == 0) return false;
  if (n >= cap) n = cap - 1;
  memcpy(out, p, n);
  out[n] = '\0';
  return true;
}

static bool resolve_git_merge_base(const char *rev, char *out, size_t cap) {
  if (!rev || !rev[0] || !out || cap == 0) return false;
  out[0] = '\0';
  if (strstr(rev, "..") != NULL) return false;
#ifdef _WIN32
  char git_exe[TMT_MAX_PATH];
  const char *path_env = getenv("PATH");
  if (!path_env || !SearchPathA(path_env, "git.exe", NULL, (DWORD)sizeof(git_exe), git_exe, NULL)) {
    return false;
  }
  SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
  HANDLE out_r = NULL, out_w = NULL;
  if (!CreatePipe(&out_r, &out_w, &sa, 0)) return false;
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  char cmdline[512];
  snprintf(cmdline, sizeof(cmdline), "git merge-base %s HEAD", rev);
  STARTUPINFOA si;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = out_w;
  si.hStdError = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_ERROR_HANDLE);
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof(pi));
  if (!CreateProcessA(git_exe, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
    CloseHandle(out_r);
    CloseHandle(out_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    return false;
  }
  CloseHandle(out_w);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  char buf[128] = "";
  DWORD got = 0;
  ReadFile(out_r, buf, (DWORD)(sizeof(buf) - 1), &got, NULL);
  buf[got] = '\0';
  CloseHandle(out_r);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD rc = 1;
  GetExitCodeProcess(pi.hProcess, &rc);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (rc != 0) return false;
#else
  int pfd[2];
  if (pipe(pfd) != 0) return false;
  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]);
    close(pfd[1]);
    return false;
  }
  if (pid == 0) {
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    close(pfd[1]);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
      dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    char *const argv[] = {"git", "merge-base", (char *)rev, "HEAD", NULL};
    execvp("git", argv);
    _exit(127);
  }
  close(pfd[1]);
  char buf[128] = "";
  size_t used = 0;
  while (used + 1 < sizeof(buf)) {
    ssize_t r = read(pfd[0], buf + used, sizeof(buf) - 1 - used);
    if (r > 0) used += (size_t)r;
    else break;
  }
  buf[used] = '\0';
  close(pfd[0]);
  int st = 0;
  while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return false;
#endif
  size_t len = strlen(buf);
  while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
    buf[--len] = '\0';
  }
  if (len == 0 || len >= cap || !valid_git_rev(buf)) return false;
  memcpy(out, buf, len + 1);
  return true;
}

bool tmt_load_git_diff_lines(tmt_config *cfg, const char *rev, char *err, size_t err_cap) {
  if (!valid_git_rev(rev)) {
    snprintf(err, err_cap, "invalid git revision '%s'", rev ? rev : "");
    return false;
  }
  cfg->has_line_scope = true;

  char mb_rev[128] = "";
  const char *diff_rev = rev;
  if (strstr(rev, "..") == NULL) {
    if (!resolve_git_merge_base(rev, mb_rev, sizeof(mb_rev))) {
      snprintf(err, err_cap,
               "failed to resolve git merge-base between '%s' and HEAD (fetch full history or pass an explicit range such as '%s..HEAD')",
               rev, rev);
      return false;
    }
    diff_rev = mb_rev;
  }

#ifdef _WIN32
  char git_exe[TMT_MAX_PATH];
  const char *path_env = getenv("PATH");
  if (!path_env || !SearchPathA(path_env, "git.exe", NULL, (DWORD)sizeof(git_exe), git_exe, NULL)) {
    snprintf(err, err_cap, "git.exe not found in PATH");
    return false;
  }
  SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
  HANDLE out_r = NULL, out_w = NULL;
  if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
    snprintf(err, err_cap, "failed to create pipe for git diff");
    return false;
  }
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  char cmdline[512];
  snprintf(cmdline, sizeof(cmdline),
           "git -c diff.noprefix=false -c diff.mnemonicPrefix=false -c core.quotepath=false diff --text --no-ext-diff --no-textconv --unified=0 --no-color %s -- *.fst",
           diff_rev);
  STARTUPINFOA si;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = out_w;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof(pi));
  if (!CreateProcessA(git_exe, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
    CloseHandle(out_r);
    CloseHandle(out_w);
    snprintf(err, err_cap, "failed to launch git diff");
    return false;
  }
  CloseHandle(out_w);
  int fd = _open_osfhandle((intptr_t)out_r, 0);
  if (fd < 0) {
    CloseHandle(out_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    snprintf(err, err_cap, "failed to read git diff output");
    return false;
  }
  FILE *fp = _fdopen(fd, "r");
  if (!fp) {
    _close(fd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    snprintf(err, err_cap, "failed to read git diff output");
    return false;
  }
#else
  int pfd[2];
  if (pipe(pfd) != 0) {
    snprintf(err, err_cap, "failed to create pipe for git diff");
    return false;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]); close(pfd[1]);
    snprintf(err, err_cap, "failed to fork git diff");
    return false;
  }
  if (pid == 0) {
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    close(pfd[1]);
    char *const argv[] = {"git", "-c", "diff.noprefix=false", "-c", "diff.mnemonicPrefix=false",
                          "-c", "core.quotepath=false",
                          "diff", "--text", "--no-ext-diff", "--no-textconv",
                          "--unified=0", "--no-color", (char *)diff_rev, "--", "*.fst", NULL};
    execvp("git", argv);
    _exit(127);
  }
  close(pfd[1]);
  FILE *fp = fdopen(pfd[0], "r");
  if (!fp) {
    close(pfd[0]);
    waitpid(pid, NULL, 0);
    snprintf(err, err_cap, "failed to read git diff output");
    return false;
  }
#endif

  char line[1024];
  char cur_file[TMT_MAX_PATH] = "";
  bool overflow = false;
  bool saw_binary_diff = false;
  bool saw_unparsed_header = false;
  while (fgets(line, sizeof(line), fp)) {
    if (strncmp(line, "Binary files ", 13) == 0 && strstr(line, ".fst") != NULL) {
      saw_binary_diff = true;
    } else if (strncmp(line, "+++ ", 4) == 0) {
      bool is_devnull = false;
      if (!parse_git_diff_plus_header(line, cur_file, sizeof(cur_file), &is_devnull)) {
        cur_file[0] = '\0';
        saw_unparsed_header = true;
      } else if (is_devnull) {
        cur_file[0] = '\0';
      }
    } else if (strncmp(line, "@@ ", 3) == 0) {
      if (!cur_file[0]) {
        if (saw_unparsed_header) continue;
        continue;
      }
      const char *plus = strchr(line, '+');
      if (plus) {
        uint32_t start = (uint32_t)strtoul(plus + 1, NULL, 10);
        uint32_t count = 1;
        const char *comma = strchr(plus + 1, ',');
        const char *space = strchr(plus + 1, ' ');
        if (comma && (!space || comma < space)) {
          count = (uint32_t)strtoul(comma + 1, NULL, 10);
        }
        if (count > 0) {
          if (cfg->line_filter_count < TMT_MAX_LINE_FILTERS) {
            tmt_line_filter *lf = &cfg->line_filters[cfg->line_filter_count++];
            snprintf(lf->file, sizeof(lf->file), "%s", cur_file);
            lf->start_line = start;
            lf->end_line = start + count - 1;
          } else {
            overflow = true;
          }
        }
      }
    }
  }
#ifdef _WIN32
  fclose(fp);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code != 0) {
    snprintf(err, err_cap, "git diff failed for revision '%s'", rev);
    return false;
  }
#else
  fclose(fp);
  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    snprintf(err, err_cap, "git diff failed for revision '%s'", rev);
    return false;
  }
#endif
  if (saw_binary_diff) {
    snprintf(err, err_cap, "git diff reported binary diff for .fst file(s); cannot determine changed lines reliably");
    return false;
  }
  if (saw_unparsed_header) {
    snprintf(err, err_cap, "git diff emitted an unparseable file header for .fst file(s)");
    return false;
  }
  if (overflow) {
    snprintf(err, err_cap, "git diff exceeded maximum supported hunks (%d)", TMT_MAX_LINE_FILTERS);
    return false;
  }
  return true;
}
