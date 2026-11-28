#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <stdlib.h>
#include <string.h>

void tmt_json_escape(FILE *out, const char *s) {
  fputc('"', out);
  for (; s && *s; s++) {
    unsigned char c = (unsigned char)*s;
    switch (c) {
      case '"':  fputs("\\\"", out); break;
      case '\\': fputs("\\\\", out); break;
      case '\b': fputs("\\b", out); break;
      case '\f': fputs("\\f", out); break;
      case '\n': fputs("\\n", out); break;
      case '\r': fputs("\\r", out); break;
      case '\t': fputs("\\t", out); break;
      default:
        if (c < 0x20) fprintf(out, "\\u%04x", c);
        else fputc(c, out);
    }
  }
  fputc('"', out);
}

static void json_escape(FILE *out, const char *s) {
  tmt_json_escape(out, s);
}

static bool is_gap_verdict(uint8_t v) {
  return v == 2 || v == 3 || v == 4 || v == 5;
}

bool tmt_baseline_load(const char *path, char ids[][128], size_t *count, size_t max_ids) {
  *count = 0;
  size_t len = 0;
  char *data = tmt_read_file(path, &len);
  if (!data) return false;
  const char *p = data;
  while ((p = strstr(p, "\"tmt-")) != NULL && *count < max_ids) {
    p++; /* skip opening quote */
    const char *end = strchr(p, '"');
    if (!end) break;
    size_t n = (size_t)(end - p);
    if (n < 128) {
      memcpy(ids[*count], p, n);
      ids[*count][n] = '\0';
      (*count)++;
    }
    p = end + 1;
  }
  free(data);
  return true;
}

bool tmt_baseline_save(const char *path, const tmt_result_list *results) {
  FILE *fp = fopen(path, "w");
  if (!fp) return false;
  fprintf(fp, "{\n  \"schemaVersion\": %d,\n  \"findings\": [\n", TMT_SCHEMA_VERSION);
  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (!is_gap_verdict(r->verdict)) continue;
    if (!first) fprintf(fp, ",\n");
    first = false;
    fprintf(fp, "    ");
    json_escape(fp, r->mutant.finding_id);
  }
  fprintf(fp, "\n  ]\n}\n");
  return fclose(fp) == 0;
}

bool tmt_checkpoint_load(const char *path, const char *expected_ctx, tmt_result_list *done) {
  FILE *fp = fopen(path, "r");
  if (!fp) return false;
  char line[1024];
  char ctx_pat[96];
  snprintf(ctx_pat, sizeof(ctx_pat), "\"ctx\":\"%s\"", expected_ctx ? expected_ctx : "");
  while (fgets(line, sizeof(line), fp)) {
    if (expected_ctx && expected_ctx[0] && strstr(line, ctx_pat) == NULL) continue;
    const char *id_key = strstr(line, "\"id\":\"");
    const char *v_key = strstr(line, "\"verdictCode\":");
    if (!id_key || !v_key) continue;
    id_key += 6;
    const char *id_end = strchr(id_key, '"');
    if (!id_end) continue;
    if (done->count >= done->capacity) {
      size_t ncap = done->capacity ? done->capacity * 2 : 64;
      tmt_trial_result *ni = (tmt_trial_result *)realloc(done->items, ncap * sizeof(*ni));
      if (!ni) break;
      done->items = ni;
      done->capacity = ncap;
    }
    tmt_trial_result *r = &done->items[done->count++];
    memset(r, 0, sizeof(*r));
    size_t n = (size_t)(id_end - id_key);
    if (n >= sizeof(r->mutant.finding_id)) n = sizeof(r->mutant.finding_id) - 1;
    memcpy(r->mutant.finding_id, id_key, n);
    r->verdict = (uint8_t)atoi(v_key + 14);
    r->proof_passed = (strstr(line, "\"proofPassed\":true") != NULL);
    r->test_ran = (strstr(line, "\"testRan\":true") != NULL);
    r->test_failed = (strstr(line, "\"testFailed\":true") != NULL);
    r->has_trace = (strstr(line, "\"hasTrace\":true") != NULL);
    r->reached = (strstr(line, "\"reached\":true") != NULL);
    r->diverged = (strstr(line, "\"diverged\":true") != NULL);
    r->has_witness = (strstr(line, "\"hasWitness\":true") != NULL);
    const char *wk = strstr(line, "\"witness\":");
    if (wk) r->witness_val = (int64_t)strtoll(wk + 10, NULL, 10);
    const char *sk = strstr(line, "\"synthesizedThreshold\":");
    if (sk) r->synthesized_threshold = (int64_t)strtoll(sk + 23, NULL, 10);
  }
  fclose(fp);
  return true;
}

bool tmt_checkpoint_append(const char *path, const char *ctx, const tmt_trial_result *res) {
  FILE *fp = fopen(path, "a");
  if (!fp) return false;
  fprintf(fp, "{\"ctx\":");
  json_escape(fp, ctx ? ctx : "");
  fprintf(fp, ",\"id\":");
  json_escape(fp, res->mutant.finding_id);
  fprintf(fp, ",\"verdictCode\":%u,\"verdict\":", (unsigned)res->verdict);
  json_escape(fp, tmt_verdict_name(res->verdict));
  fprintf(fp, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"hasTrace\":%s,"
              "\"reached\":%s,\"diverged\":%s,\"hasWitness\":%s,"
              "\"witness\":%lld,\"synthesizedThreshold\":%lld,\"durationMs\":%.2f}\n",
          res->proof_passed ? "true" : "false",
          res->test_ran ? "true" : "false",
          res->test_failed ? "true" : "false",
          res->has_trace ? "true" : "false",
          res->reached ? "true" : "false",
          res->diverged ? "true" : "false",
          res->has_witness ? "true" : "false",
          (long long)res->witness_val,
          (long long)res->synthesized_threshold,
          res->duration_ms);
  return fclose(fp) == 0;
}

static void emit_text(const tmt_result_list *results, FILE *out) {
  size_t proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, ignored = 0, suppressed = 0;

  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->suppressed_by_baseline) { suppressed++; continue; }
    switch (r->verdict) {
      case 1: proof_killed++; break;
      case 2: spec_gaps++; break;
      case 3: input_gaps++; break;
      case 4: assertion_gaps++; break;
      case 5: survived++; break;
      case 6: unreached++; break;
      case 7: timeouts++; break;
      case 8: ignored++; break;
      default: break;
    }

    if (r->verdict == 1 || r->verdict == 8) continue;

    const char *label = "SURVIVED";
    if (r->verdict == 2) label = "SPEC GAP";
    else if (r->verdict == 3) label = "INPUT GAP";
    else if (r->verdict == 4) label = "ASSERTION GAP";
    else if (r->verdict == 6) label = "UNREACHED";
    else if (r->verdict == 7) label = "TIMEOUT";

    fprintf(out, "%-14s %s:%u:%u  %s: `%s` -> `%s`\n",
            label, r->mutant.file,
            r->mutant.cand.edit.line, r->mutant.cand.edit.col,
            tmt_rule_name(r->mutant.cand.rule_id),
            r->mutant.original_text, r->mutant.replacement_text);
    if (r->mutant.source_line[0]) {
      fprintf(out, "  | %s\n", r->mutant.source_line);
    }
    if (r->verdict == 2) {
      fprintf(out, "  F* proof accepted the mutated implementation%s\n",
              r->test_failed ? " (caught by Layer 2 test)" : "");
      fprintf(out, "  strengthen `ensures` / refinement contract (or suppress if equivalent: `// tmt:ignore equivalent`)\n");
    } else if (r->verdict == 3 && r->has_witness) {
      fprintf(out, "  F* proof and tests accepted mutant; missing witness input = %lld\n",
              (long long)r->witness_val);
    } else if (r->verdict == 4) {
      fprintf(out, "  F* proof accepted mutant and runtime trace diverged, yet tests passed\n");
    } else if (r->verdict == 7 && r->detail[0]) {
      fprintf(out, "  %s\n", r->detail);
    }
  }

  fprintf(out,
          "\nSummary: %zu total | %zu proof_killed | %zu spec_gap | %zu input_gap | "
          "%zu assertion_gap | %zu survived | %zu unreached | %zu timeout | %zu ignored",
          results->count, proof_killed, spec_gaps, input_gaps,
          assertion_gaps, survived, unreached, timeouts, ignored);
  if (suppressed > 0) fprintf(out, " | %zu baselined", suppressed);
  fprintf(out, "\n");
}

static void emit_json_item(const tmt_trial_result *r, FILE *out) {
  fprintf(out, "{\"id\":");
  json_escape(out, r->mutant.finding_id);
  fprintf(out, ",\"file\":");
  json_escape(out, r->mutant.file);
  fprintf(out, ",\"line\":%u,\"column\":%u,\"rule\":",
          r->mutant.cand.edit.line, r->mutant.cand.edit.col);
  json_escape(out, tmt_rule_name(r->mutant.cand.rule_id));
  fprintf(out, ",\"original\":");
  json_escape(out, r->mutant.original_text);
  fprintf(out, ",\"replacement\":");
  json_escape(out, r->mutant.replacement_text);
  fprintf(out, ",\"verdict\":");
  json_escape(out, tmt_verdict_name(r->verdict));
  fprintf(out, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"suppressed\":%s,\"durationMs\":%.2f",
          r->proof_passed ? "true" : "false",
          r->test_ran ? "true" : "false",
          r->test_failed ? "true" : "false",
          r->suppressed_by_baseline ? "true" : "false",
          r->duration_ms);
  if (r->has_witness) {
    fprintf(out, ",\"witness\":%lld,\"synthesizedThreshold\":%lld",
            (long long)r->witness_val, (long long)r->synthesized_threshold);
  }
  fprintf(out, "}");
}

static void emit_json(const tmt_result_list *results, FILE *out) {
  size_t proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, ignored = 0;
  for (size_t i = 0; i < results->count; i++) {
    switch (results->items[i].verdict) {
      case 1: proof_killed++; break;
      case 2: spec_gaps++; break;
      case 3: input_gaps++; break;
      case 4: assertion_gaps++; break;
      case 5: survived++; break;
      case 6: unreached++; break;
      case 7: timeouts++; break;
      case 8: ignored++; break;
      default: break;
    }
  }
  fprintf(out,
    "{\n  \"schemaVersion\": %d,\n  \"tool\": \"targeted-mutation-fstar\",\n  \"version\": \"%s\",\n"
    "  \"summary\": {\"total\": %zu, \"proofKilled\": %zu, \"specGap\": %zu, \"inputGap\": %zu, "
    "\"assertionGap\": %zu, \"survived\": %zu, \"unreached\": %zu, \"timeout\": %zu, \"ignored\": %zu},\n"
    "  \"results\": [\n",
    TMT_SCHEMA_VERSION, TMT_VERSION,
    results->count, proof_killed, spec_gaps, input_gaps,
    assertion_gaps, survived, unreached, timeouts, ignored);
  for (size_t i = 0; i < results->count; i++) {
    fprintf(out, "    ");
    emit_json_item(&results->items[i], out);
    if (i + 1 < results->count) fputc(',', out);
    fputc('\n', out);
  }
  fprintf(out, "  ]\n}\n");
}

static void emit_jsonl(const tmt_result_list *results, FILE *out) {
  for (size_t i = 0; i < results->count; i++) {
    emit_json_item(&results->items[i], out);
    fputc('\n', out);
  }
}

static void emit_sarif(const tmt_result_list *results, FILE *out) {
  fprintf(out,
    "{\n"
    "  \"$schema\": \"https://json.schemastore.org/sarif-2.1.0.json\",\n"
    "  \"version\": \"2.1.0\",\n"
    "  \"runs\": [{\n"
    "    \"tool\": {\n"
    "      \"driver\": {\n"
    "        \"name\": \"targeted-mutation-fstar\",\n"
    "        \"version\": \"%s\",\n"
    "        \"informationUri\": \"https://github.com/t-k/targeted-mutation-fstar\"\n"
    "      }\n"
    "    },\n"
    "    \"results\": [\n",
    TMT_VERSION);

  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->suppressed_by_baseline || !is_gap_verdict(r->verdict)) continue;
    if (!first) fprintf(out, ",\n");
    first = false;
    char msg[256];
    snprintf(msg, sizeof(msg), "%s: `%s` -> `%s` (%s)",
             tmt_verdict_name(r->verdict),
             r->mutant.original_text, r->mutant.replacement_text,
             tmt_rule_name(r->mutant.cand.rule_id));
    fprintf(out, "      {\"ruleId\": ");
    json_escape(out, tmt_rule_name(r->mutant.cand.rule_id));
    fprintf(out, ", \"level\": \"%s\", \"message\": {\"text\": ",
            r->verdict == 2 ? "warning" : "error");
    json_escape(out, msg);
    fprintf(out, "}, \"locations\": [{\"physicalLocation\": {\"artifactLocation\": {\"uri\": ");
    json_escape(out, r->mutant.file);
    fprintf(out, "}, \"region\": {\"startLine\": %u, \"startColumn\": %u}}}]}",
            r->mutant.cand.edit.line, r->mutant.cand.edit.col);
  }
  fprintf(out, "\n    ]\n  }]\n}\n");
}

void tmt_report_emit(const tmt_config *cfg, const tmt_result_list *results, FILE *out) {
  switch (cfg->format) {
    case TMT_FMT_JSON:  emit_json(results, out); break;
    case TMT_FMT_JSONL: emit_jsonl(results, out); break;
    case TMT_FMT_SARIF: emit_sarif(results, out); break;
    case TMT_FMT_TEXT:
    default:            emit_text(results, out); break;
  }
}
