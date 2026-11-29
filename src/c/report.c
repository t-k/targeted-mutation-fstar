#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"

#include <stdlib.h>
#include <string.h>

void tmt_json_escape(FILE *out, const char *s) {
  fputc('"', out);
  const unsigned char *p = (const unsigned char *)s;
  while (p && *p) {
    unsigned char c = *p;
    if (c < 0x80) {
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
      p++;
    } else if (c >= 0xC2 && c <= 0xDF && (p[1] & 0xC0) == 0x80) {
      fputc(p[0], out); fputc(p[1], out);
      p += 2;
    } else if (c >= 0xE0 && c <= 0xEF &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
               !(c == 0xE0 && p[1] < 0xA0) && !(c == 0xED && p[1] >= 0xA0)) {
      fputc(p[0], out); fputc(p[1], out); fputc(p[2], out);
      p += 3;
    } else if (c >= 0xF0 && c <= 0xF4 &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80 &&
               !(c == 0xF0 && p[1] < 0x90) && !(c == 0xF4 && p[1] >= 0x90)) {
      fputc(p[0], out); fputc(p[1], out); fputc(p[2], out); fputc(p[3], out);
      p += 4;
    } else {
      fputs("\\ufffd", out);
      p++;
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

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

static bool parse_hex4(const char *p, uint32_t *out) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    int d = hex_val(p[i]);
    if (d < 0) return false;
    v = (v << 4) | (uint32_t)d;
  }
  *out = v;
  return true;
}

static bool append_byte(char **buf, size_t *len, size_t *cap, char b) {
  if (!buf) return true;
  if (*len + 2 > *cap) {
    size_t ncap = (*cap == 0) ? 64 : (*cap * 2);
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
  }
  (*buf)[(*len)++] = b;
  (*buf)[*len] = '\0';
  return true;
}

static bool append_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
  if (cp <= 0x7F) {
    return append_byte(buf, len, cap, (char)cp);
  } else if (cp <= 0x7FF) {
    return append_byte(buf, len, cap, (char)(0xC0 | (cp >> 6))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    return append_byte(buf, len, cap, (char)(0xE0 | (cp >> 12))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 6) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    return append_byte(buf, len, cap, (char)(0xF0 | (cp >> 18))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 12) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | ((cp >> 6) & 0x3F))) &&
           append_byte(buf, len, cap, (char)(0x80 | (cp & 0x3F)));
  }
  return true;
}

static bool read_json_quoted_alloc(const char **pp, char **out_str) {
  const char *p = *pp;
  if (*p != '"') return false;
  p++;
  char *buf = NULL;
  size_t len = 0, cap = 0;
  if (out_str) {
    buf = (char *)malloc(64);
    if (!buf) return false;
    buf[0] = '\0';
    cap = 64;
  }
  while (*p && *p != '"') {
    char ch = *p++;
    if (ch == '\\' && *p) {
      char esc = *p++;
      if (esc == 'u') {
        uint32_t u1 = 0;
        if (p[0] && p[1] && p[2] && p[3] && parse_hex4(p, &u1)) {
          p += 4;
          if (u1 >= 0xD800 && u1 <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
            uint32_t u2 = 0;
            if (p[2] && p[3] && p[4] && p[5] && parse_hex4(p + 2, &u2) &&
                u2 >= 0xDC00 && u2 <= 0xDFFF) {
              p += 6;
              u1 = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
            }
          }
          if (out_str && !append_utf8(&buf, &len, &cap, u1)) { free(buf); return false; }
          continue;
        }
      }
      switch (esc) {
        case '"':  ch = '"'; break;
        case '\\': ch = '\\'; break;
        case '/':  ch = '/'; break;
        case 'b':  ch = '\b'; break;
        case 'f':  ch = '\f'; break;
        case 'n':  ch = '\n'; break;
        case 'r':  ch = '\r'; break;
        case 't':  ch = '\t'; break;
        default:   ch = esc; break;
      }
    }
    if (out_str && !append_byte(&buf, &len, &cap, ch)) { free(buf); return false; }
  }
  if (*p == '"') p++;
  *pp = p;
  if (out_str) *out_str = buf;
  return true;
}

static bool read_json_quoted(const char **pp, char *out, size_t cap) {
  if (!out || cap == 0) return read_json_quoted_alloc(pp, NULL);
  char *tmp = NULL;
  if (!read_json_quoted_alloc(pp, &tmp)) return false;
  snprintf(out, cap, "%s", tmp ? tmp : "");
  free(tmp);
  return true;
}

static char *dup_str(const char *s) {
  size_t n = s ? strlen(s) : 0;
  char *d = (char *)malloc(n + 1);
  if (!d) return NULL;
  if (n > 0) memcpy(d, s, n);
  d[n] = '\0';
  return d;
}

void tmt_baseline_free(tmt_baseline_entry *entries, size_t count) {
  if (!entries) return;
  for (size_t i = 0; i < count; i++) {
    free(entries[i].reason);
    entries[i].reason = NULL;
  }
}

static void add_baseline_entry(tmt_baseline_entry *entries, size_t *count, size_t max_entries,
                               const char *id, const char *file, uint32_t line,
                               const char *rule, const char *orig, const char *repl,
                               const char *reason) {
  if (!id || !id[0]) return;
  for (size_t i = 0; i < *count; i++) {
    if (strcmp(entries[i].id, id) == 0) {
      if (reason && reason[0] && (!entries[i].reason || !entries[i].reason[0])) {
        free(entries[i].reason);
        entries[i].reason = dup_str(reason);
      }
      if (file && file[0] && !entries[i].file[0]) snprintf(entries[i].file, sizeof(entries[i].file), "%s", file);
      if (line > 0 && entries[i].line == 0) entries[i].line = line;
      if (rule && rule[0] && !entries[i].rule[0]) snprintf(entries[i].rule, sizeof(entries[i].rule), "%s", rule);
      if (orig && orig[0] && !entries[i].original[0]) snprintf(entries[i].original, sizeof(entries[i].original), "%s", orig);
      if (repl && repl[0] && !entries[i].replacement[0]) snprintf(entries[i].replacement, sizeof(entries[i].replacement), "%s", repl);
      return;
    }
  }
  if (*count >= max_entries) return;
  tmt_baseline_entry *e = &entries[*count];
  memset(e, 0, sizeof(*e));
  snprintf(e->id, sizeof(e->id), "%s", id);
  if (file && file[0]) snprintf(e->file, sizeof(e->file), "%s", file);
  e->line = line;
  if (rule && rule[0]) snprintf(e->rule, sizeof(e->rule), "%s", rule);
  if (orig && orig[0]) snprintf(e->original, sizeof(e->original), "%s", orig);
  if (repl && repl[0]) snprintf(e->replacement, sizeof(e->replacement), "%s", repl);
  e->reason = dup_str(reason ? reason : "");
  (*count)++;
}

bool tmt_baseline_load(const char *path, tmt_baseline_entry *entries, size_t *count, size_t max_entries) {
  *count = 0;
  size_t len = 0;
  char *data = tmt_read_file(path, &len);
  if (!data) return false;

  const char *p = data;
  /* Locate the findings or ids array if present, else scan full document */
  const char *arr = strstr(data, "\"findings\"");
  if (!arr) arr = strstr(data, "\"ids\"");
  if (arr) {
    const char *lb = strchr(arr, '[');
    if (lb) p = lb + 1;
  }

  while (*p && *count < max_entries) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
    if (!*p || *p == ']') break;
    if (*p == '"') {
      /* Legacy string entry: "tmt-..." */
      char id[128] = "";
      if (read_json_quoted(&p, id, sizeof(id)) && strncmp(id, "tmt-", 4) == 0) {
        add_baseline_entry(entries, count, max_entries, id, "", 0, "", "", "", "");
      }
    } else if (*p == '{') {
      /* Structured object entry: {"id": "tmt-...", ..., "reason": "..."} */
      p++;
      char id[128] = "";
      char file[TMT_MAX_PATH] = "";
      uint32_t line_no = 0;
      char rule[64] = "";
      char orig[64] = "";
      char repl[64] = "";
      char *reason = NULL;
      int depth = 1;
      while (*p && depth > 0) {
        if (*p == '"') {
          char key[64] = "";
          read_json_quoted(&p, key, sizeof(key));
          const char *q = p;
          while (*q && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
          if (*q == ':') {
            q++;
            while (*q && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
            if (depth == 1 && *q == '"') {
              p = q;
              if (strcmp(key, "id") == 0) {
                read_json_quoted(&p, id, sizeof(id));
              } else if (strcmp(key, "file") == 0) {
                read_json_quoted(&p, file, sizeof(file));
              } else if (strcmp(key, "rule") == 0) {
                read_json_quoted(&p, rule, sizeof(rule));
              } else if (strcmp(key, "original") == 0) {
                read_json_quoted(&p, orig, sizeof(orig));
              } else if (strcmp(key, "replacement") == 0) {
                read_json_quoted(&p, repl, sizeof(repl));
              } else if (strcmp(key, "reason") == 0) {
                free(reason);
                reason = NULL;
                read_json_quoted_alloc(&p, &reason);
              } else {
                read_json_quoted(&p, NULL, 0);
              }
              continue;
            } else if (depth == 1 && strcmp(key, "line") == 0 && *q >= '0' && *q <= '9') {
              char *endp = NULL;
              line_no = (uint32_t)strtoul(q, &endp, 10);
              p = endp ? endp : q + 1;
              continue;
            }
          }
          continue;
        }
        if (*p == '{') depth++;
        else if (*p == '}') depth--;
        p++;
      }
      if (id[0] == 't' && strncmp(id, "tmt-", 4) == 0) {
        add_baseline_entry(entries, count, max_entries, id, file, line_no, rule, orig, repl, reason ? reason : "");
      }
      free(reason);
    } else {
      p++;
    }
  }
  free(data);
  return true;
}

static const char *lookup_baseline_reason(const tmt_baseline_entry *entries, size_t count, const char *id) {
  if (!entries || !id) return "";
  for (size_t i = 0; i < count; i++) {
    if (strcmp(entries[i].id, id) == 0 && entries[i].reason && entries[i].reason[0]) {
      return entries[i].reason;
    }
  }
  return "";
}

static bool results_contain_id(const tmt_result_list *results, const char *id) {
  if (!results || !id) return false;
  for (size_t i = 0; i < results->count; i++) {
    if (strcmp(results->items[i].mutant.finding_id, id) == 0) return true;
  }
  return false;
}

static void emit_baseline_entry_json(FILE *fp, const char *id, const char *file, uint32_t line,
                                     const char *rule, const char *orig, const char *repl,
                                     const char *reason) {
  fprintf(fp, "    {\"id\": ");
  json_escape(fp, id);
  fprintf(fp, ", \"file\": ");
  json_escape(fp, file ? file : "");
  fprintf(fp, ", \"line\": %u, \"rule\": ", line);
  json_escape(fp, rule ? rule : "");
  fprintf(fp, ", \"original\": ");
  json_escape(fp, orig ? orig : "");
  fprintf(fp, ", \"replacement\": ");
  json_escape(fp, repl ? repl : "");
  fprintf(fp, ", \"reason\": ");
  json_escape(fp, reason ? reason : "");
  fprintf(fp, "}");
}

bool tmt_baseline_save_ex(const char *path, const tmt_result_list *results,
                          const tmt_baseline_entry *existing, size_t existing_count,
                          bool merge_out_of_scope,
                          size_t *preserved_out, size_t *removed_out) {
  if (preserved_out) *preserved_out = 0;
  if (removed_out) *removed_out = 0;

  /* Collect combined prior entries from --baseline and destination file on disk */
  tmt_baseline_entry *prior = (tmt_baseline_entry *)calloc(4096, sizeof(tmt_baseline_entry));
  size_t prior_count = 0;
  if (prior) {
    for (size_t i = 0; i < existing_count && prior_count < 4096; i++) {
      add_baseline_entry(prior, &prior_count, 4096,
                         existing[i].id, existing[i].file, existing[i].line,
                         existing[i].rule, existing[i].original, existing[i].replacement,
                         existing[i].reason ? existing[i].reason : "");
    }
    if (tmt_file_exists(path)) {
      tmt_baseline_entry *disk = (tmt_baseline_entry *)calloc(4096, sizeof(tmt_baseline_entry));
      size_t disk_count = 0;
      if (disk) {
        tmt_baseline_load(path, disk, &disk_count, 4096);
        for (size_t i = 0; i < disk_count && prior_count < 4096; i++) {
          add_baseline_entry(prior, &prior_count, 4096,
                             disk[i].id, disk[i].file, disk[i].line,
                             disk[i].rule, disk[i].original, disk[i].replacement,
                             disk[i].reason ? disk[i].reason : "");
        }
        tmt_baseline_free(disk, disk_count);
        free(disk);
      }
    }
  }

  char tmp_path[TMT_MAX_PATH];
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
  FILE *fp = fopen(tmp_path, "w");
  if (!fp) {
    tmt_baseline_free(prior, prior_count);
    free(prior);
    return false;
  }
  fprintf(fp, "{\n  \"schemaVersion\": %d,\n  \"findings\": [\n", TMT_SCHEMA_VERSION);
  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (!is_gap_verdict(r->verdict)) continue;
    if (!first) fprintf(fp, ",\n");
    first = false;
    const char *reason = lookup_baseline_reason(prior, prior_count, r->mutant.finding_id);
    emit_baseline_entry_json(fp,
                             r->mutant.finding_id,
                             r->mutant.canonical_file[0] ? r->mutant.canonical_file : r->mutant.file,
                             r->mutant.cand.edit.line,
                             tmt_rule_name(r->mutant.cand.rule_id),
                             r->mutant.original_text,
                             r->mutant.replacement_text,
                             reason);
  }

  size_t preserved = 0, removed = 0;
  for (size_t i = 0; i < prior_count; i++) {
    bool in_results = results_contain_id(results, prior[i].id);
    if (!in_results) {
      if (merge_out_of_scope) {
        if (!first) fprintf(fp, ",\n");
        first = false;
        emit_baseline_entry_json(fp, prior[i].id, prior[i].file, prior[i].line,
                                 prior[i].rule, prior[i].original, prior[i].replacement,
                                 prior[i].reason ? prior[i].reason : "");
        preserved++;
      } else {
        removed++;
      }
    } else {
      /* Was evaluated in this run: preserve if still gap OR inconclusive (timeout/infra_error) */
      bool still_gap = false;
      bool inconclusive = false;
      for (size_t j = 0; j < results->count; j++) {
        if (strcmp(results->items[j].mutant.finding_id, prior[i].id) == 0) {
          if (is_gap_verdict(results->items[j].verdict) && !results->items[j].unevaluated) still_gap = true;
          else if (results->items[j].unevaluated || results->items[j].verdict == 7 || results->items[j].infra_error) inconclusive = true;
          break;
        }
      }
      if (!still_gap && inconclusive) {
        if (!first) fprintf(fp, ",\n");
        first = false;
        emit_baseline_entry_json(fp, prior[i].id, prior[i].file, prior[i].line,
                                 prior[i].rule, prior[i].original, prior[i].replacement,
                                 prior[i].reason ? prior[i].reason : "");
        preserved++;
      } else if (!still_gap) {
        removed++;
      }
    }
  }

  fprintf(fp, "\n  ]\n}\n");
  bool closed_ok = (fclose(fp) == 0);
  tmt_baseline_free(prior, prior_count);
  free(prior);
  if (!closed_ok) {
    remove(tmp_path);
    return false;
  }
#ifdef _WIN32
  remove(path);
#endif
  if (rename(tmp_path, path) != 0) {
    remove(tmp_path);
    return false;
  }
  if (preserved_out) *preserved_out = preserved;
  if (removed_out) *removed_out = removed;
  return true;
}

bool tmt_baseline_save(const char *path, const tmt_result_list *results,
                       const tmt_baseline_entry *existing, size_t existing_count) {
  return tmt_baseline_save_ex(path, results, existing, existing_count, false, NULL, NULL);
}

bool tmt_checkpoint_reset_stale(const char *path, const char *expected_ctx) {
  FILE *in = fopen(path, "r");
  if (!in) return false;
  char tmp_path[TMT_MAX_PATH];
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
  FILE *out = fopen(tmp_path, "w");
  if (!out) {
    fclose(in);
    return false;
  }
  char ctx_pat[96];
  snprintf(ctx_pat, sizeof(ctx_pat), "\"ctx\":\"%s\"", expected_ctx ? expected_ctx : "");
  char line[2048];
  bool ok = true;
  while (fgets(line, sizeof(line), in)) {
    if (expected_ctx && expected_ctx[0] && strstr(line, ctx_pat) != NULL) {
      if (fputs(line, out) == EOF) { ok = false; break; }
    }
  }
  fclose(in);
  if (fclose(out) != 0) ok = false;
  if (!ok) {
    remove(tmp_path);
    return false;
  }
#ifdef _WIN32
  remove(path);
#endif
  if (rename(tmp_path, path) != 0) {
    remove(tmp_path);
    return false;
  }
  return true;
}

bool tmt_checkpoint_load_ex(const char *path, const char *expected_ctx,
                            const char *expected_proof_ctx, bool reuse_proof_only,
                            tmt_result_list *done, size_t *mismatched_out) {
  if (mismatched_out) *mismatched_out = 0;
  FILE *fp = fopen(path, "r");
  if (!fp) return false;
  char line[2048];
  char ctx_pat[96];
  char pctx_pat[96];
  snprintf(ctx_pat, sizeof(ctx_pat), "\"ctx\":\"%s\"", expected_ctx ? expected_ctx : "");
  snprintf(pctx_pat, sizeof(pctx_pat), "\"proofCtx\":\"%s\"", expected_proof_ctx ? expected_proof_ctx : "");
  while (fgets(line, sizeof(line), fp)) {
    bool ctx_match = (!expected_ctx || !expected_ctx[0] || strstr(line, ctx_pat) != NULL);
    bool pctx_match = (reuse_proof_only && expected_proof_ctx && expected_proof_ctx[0] &&
                       strstr(line, pctx_pat) != NULL);
    if (!ctx_match && !pctx_match) {
      if (strstr(line, "\"ctx\":\"") != NULL && mismatched_out) (*mismatched_out)++;
      continue;
    }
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
    r->grace_exited = (strstr(line, "\"graceExited\":true") != NULL);
    r->grace_escalated = (strstr(line, "\"graceEscalated\":true") != NULL);
    r->ignored_killable = (strstr(line, "\"ignoredKillable\":true") != NULL);
    const char *wk = strstr(line, "\"witness\":");
    if (wk) r->witness_val = (int64_t)strtoll(wk + 10, NULL, 10);
    const char *sk = strstr(line, "\"synthesizedThreshold\":");
    if (sk) r->synthesized_threshold = (int64_t)strtoll(sk + 23, NULL, 10);
    const char *dk = strstr(line, "\"durationMs\":");
    if (dk) r->duration_ms = strtod(dk + 13, NULL);
    const char *detk = strstr(line, "\"detail\":");
    if (detk) {
      const char *dp = detk + 9;
      if (*dp == '"') read_json_quoted(&dp, r->detail, sizeof(r->detail));
    }
  }
  fclose(fp);
  return true;
}

bool tmt_checkpoint_load(const char *path, const char *expected_ctx,
                         tmt_result_list *done, size_t *mismatched_out) {
  return tmt_checkpoint_load_ex(path, expected_ctx, NULL, false, done, mismatched_out);
}

bool tmt_checkpoint_append_ex(const char *path, const char *ctx, const char *proof_ctx,
                              const tmt_trial_result *res) {
  FILE *fp = fopen(path, "a");
  if (!fp) return false;
  fprintf(fp, "{\"ctx\":");
  json_escape(fp, ctx ? ctx : "");
  if (proof_ctx && proof_ctx[0]) {
    fprintf(fp, ",\"proofCtx\":");
    json_escape(fp, proof_ctx);
  }
  fprintf(fp, ",\"id\":");
  json_escape(fp, res->mutant.finding_id);
  fprintf(fp, ",\"verdictCode\":%u,\"verdict\":", (unsigned)res->verdict);
  json_escape(fp, tmt_verdict_name(res->verdict));
  fprintf(fp, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"hasTrace\":%s,"
              "\"reached\":%s,\"diverged\":%s,\"hasWitness\":%s,\"graceExited\":%s,\"graceEscalated\":%s,"
              "\"ignoredKillable\":%s,\"witness\":%lld,\"synthesizedThreshold\":%lld,\"durationMs\":%.2f",
          res->proof_passed ? "true" : "false",
          res->test_ran ? "true" : "false",
          res->test_failed ? "true" : "false",
          res->has_trace ? "true" : "false",
          res->reached ? "true" : "false",
          res->diverged ? "true" : "false",
          res->has_witness ? "true" : "false",
          res->grace_exited ? "true" : "false",
          res->grace_escalated ? "true" : "false",
          res->ignored_killable ? "true" : "false",
          (long long)res->witness_val,
          (long long)res->synthesized_threshold,
          res->duration_ms);
  if (res->detail[0]) {
    fprintf(fp, ",\"detail\":");
    json_escape(fp, res->detail);
  }
  fputs("}\n", fp);
  return fclose(fp) == 0;
}

bool tmt_checkpoint_append(const char *path, const char *ctx, const tmt_trial_result *res) {
  return tmt_checkpoint_append_ex(path, ctx, NULL, res);
}

static void emit_text(const tmt_result_list *results, const tmt_report_meta *meta, FILE *out) {
  size_t evaluated = 0, proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, ignored = 0, suppressed = 0;
  size_t grace_exited = 0, grace_escalated = 0, ignored_killable = 0, unevaluated = 0;

  if (meta && meta->baseline_failed) {
    fprintf(out, "BASELINE FAILED (%s): %s\n",
            meta->baseline_stage[0] ? meta->baseline_stage : "unknown",
            meta->baseline_error[0] ? meta->baseline_error : "baseline failed");
    if (meta->baseline_timings && meta->baseline_timing_count > 0) {
      fprintf(out, "Baseline timings:\n");
      for (size_t i = 0; i < meta->baseline_timing_count; i++) {
        const tmt_baseline_timing *bt = &meta->baseline_timings[i];
        fprintf(out, "  %s: %.1fs (%s)\n", bt->file, bt->duration_ms / 1000.0, bt->status);
      }
    }
    return;
  }

  if (meta && meta->trace_baseline_failed && meta->trace_warning[0]) {
    fprintf(out, "WARNING: %s\n", meta->trace_warning);
  }

  for (size_t i = 0; i < results->count; i++) {
    const tmt_trial_result *r = &results->items[i];
    if (r->unevaluated) { unevaluated++; continue; }
    evaluated++;
    if (r->grace_exited) grace_exited++;
    if (r->grace_escalated) grace_escalated++;
    if (r->ignored_killable) ignored_killable++;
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

    if (r->verdict == 1 || (r->verdict == 8 && !r->ignored_killable)) continue;

    const char *label = "SURVIVED";
    if (r->verdict == 2) label = "SPEC GAP";
    else if (r->verdict == 3) label = "INPUT GAP";
    else if (r->verdict == 4) label = "ASSERTION GAP";
    else if (r->verdict == 6) label = "UNREACHED";
    else if (r->verdict == 7) label = "TIMEOUT";
    else if (r->verdict == 8 && r->ignored_killable) label = "IGNORED (KILL)";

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
    } else if (r->verdict == 8 && r->ignored_killable && r->detail[0]) {
      fprintf(out, "  %s\n", r->detail);
    }
  }

  size_t total_uneval = (meta && meta->unevaluated_count > unevaluated) ? meta->unevaluated_count : unevaluated;
  fprintf(out,
          "\nSummary: %zu total | %zu proof_killed | %zu spec_gap | %zu input_gap | "
          "%zu assertion_gap | %zu survived | %zu unreached | %zu timeout | %zu ignored",
          evaluated, proof_killed, spec_gaps, input_gaps,
          assertion_gaps, survived, unreached, timeouts, ignored);
  if (ignored_killable > 0) fprintf(out, " | %zu ignored_killable", ignored_killable);
  if (grace_exited > 0) fprintf(out, " | %zu grace_exited", grace_exited);
  if (grace_escalated > 0) fprintf(out, " | %zu forced_kill", grace_escalated);
  if (suppressed > 0) fprintf(out, " | %zu baselined", suppressed);
  if ((meta && meta->incomplete) || total_uneval > 0) {
    fprintf(out, " | %zu unevaluated (incomplete)", total_uneval);
  }
  if (meta) {
    fprintf(out, " | scope: %s", meta->check_dependents ? "module+dependents" : "module");
  }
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
  if (r->mutant.enclosing_fn[0]) {
    fprintf(out, ",\"enclosingFn\":");
    json_escape(out, r->mutant.enclosing_fn);
  }
  fprintf(out, ",\"verdict\":");
  json_escape(out, tmt_verdict_name(r->verdict));
  fprintf(out, ",\"proofPassed\":%s,\"testRan\":%s,\"testFailed\":%s,\"suppressed\":%s,\"durationMs\":%.2f",
          r->proof_passed ? "true" : "false",
          r->test_ran ? "true" : "false",
          r->test_failed ? "true" : "false",
          r->suppressed_by_baseline ? "true" : "false",
          r->duration_ms);
  if (r->grace_exited) {
    fprintf(out, ",\"graceExited\":true");
  }
  if (r->grace_escalated) {
    fprintf(out, ",\"graceEscalated\":true");
  }
  if (r->ignored_killable) {
    fprintf(out, ",\"ignoredKillable\":true");
  }
  if (r->infra_error) {
    fprintf(out, ",\"infraError\":true");
  }
  if (r->has_witness) {
    fprintf(out, ",\"witness\":%lld,\"synthesizedThreshold\":%lld",
            (long long)r->witness_val, (long long)r->synthesized_threshold);
  }
  if (r->detail[0]) {
    fprintf(out, ",\"detail\":");
    json_escape(out, r->detail);
  }
  fprintf(out, "}");
}

static void emit_json(const tmt_result_list *results, const tmt_report_meta *meta, FILE *out) {
  size_t evaluated = 0, proof_killed = 0, spec_gaps = 0, input_gaps = 0, assertion_gaps = 0;
  size_t survived = 0, unreached = 0, timeouts = 0, ignored = 0;
  size_t grace_exited = 0, grace_escalated = 0, ignored_killable = 0, unevaluated = 0;
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) { unevaluated++; continue; }
    evaluated++;
    if (results->items[i].grace_exited) grace_exited++;
    if (results->items[i].grace_escalated) grace_escalated++;
    if (results->items[i].ignored_killable) ignored_killable++;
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
  size_t total_uneval = (meta && meta->unevaluated_count > unevaluated) ? meta->unevaluated_count : unevaluated;
  bool baseline_failed = (meta && meta->baseline_failed);
  bool is_incomplete = baseline_failed || (meta && meta->incomplete) || total_uneval > 0;
  const char *eval_state = baseline_failed ? "baseline-failed" : (is_incomplete ? "incomplete" : "complete");
  fprintf(out,
    "{\n  \"schemaVersion\": %d,\n  \"tool\": \"targeted-mutation-fstar\",\n  \"version\": \"%s\",\n"
    "  \"evaluation\": \"%s\",\n"
    "  \"verificationScope\": \"%s\",\n",
    TMT_SCHEMA_VERSION, TMT_VERSION, eval_state,
    (meta && meta->check_dependents) ? "module+dependents" : "module");
  if (baseline_failed) {
    fprintf(out, "  \"baselineStage\": ");
    json_escape(out, meta->baseline_stage[0] ? meta->baseline_stage : "unknown");
    fprintf(out, ",\n  \"baselineError\": ");
    json_escape(out, meta->baseline_error);
    fprintf(out, ",\n");
    if (meta->baseline_timings && meta->baseline_timing_count > 0) {
      fprintf(out, "  \"baselineTimings\": [\n");
      for (size_t i = 0; i < meta->baseline_timing_count; i++) {
        const tmt_baseline_timing *bt = &meta->baseline_timings[i];
        fprintf(out, "    {\"file\": ");
        json_escape(out, bt->file);
        fprintf(out, ", \"durationMs\": %.2f, \"status\": ", bt->duration_ms);
        json_escape(out, bt->status);
        fprintf(out, "}%s\n", (i + 1 < meta->baseline_timing_count) ? "," : "");
      }
      fprintf(out, "  ],\n");
    }
  }
  if (is_incomplete) {
    fprintf(out, "  \"incomplete\": true,\n  \"unevaluated\": %zu,\n", total_uneval);
  }
  if (meta && meta->trace_baseline_failed) {
    fprintf(out, "  \"traceBaselineFailed\": true,\n  \"traceWarning\": ");
    json_escape(out, meta->trace_warning);
    fprintf(out, ",\n");
  }
  fprintf(out,
    "  \"summary\": {\"total\": %zu, \"proofKilled\": %zu, \"specGap\": %zu, \"inputGap\": %zu, "
    "\"assertionGap\": %zu, \"survived\": %zu, \"unreached\": %zu, \"timeout\": %zu, \"ignored\": %zu, "
    "\"graceExited\": %zu, \"graceEscalated\": %zu",
    evaluated, proof_killed, spec_gaps, input_gaps,
    assertion_gaps, survived, unreached, timeouts, ignored,
    grace_exited, grace_escalated);
  if ((meta && meta->audit_ignores) || ignored_killable > 0) {
    fprintf(out, ", \"ignoredKillable\": %zu", ignored_killable);
  }
  if (is_incomplete) {
    fprintf(out, ", \"unevaluated\": %zu", total_uneval);
  }
  fprintf(out, "},\n  \"results\": [\n");
  bool first = true;
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) continue;
    if (!first) fprintf(out, ",\n");
    first = false;
    fprintf(out, "    ");
    emit_json_item(&results->items[i], out);
  }
  if (!first) fputc('\n', out);
  fprintf(out, "  ]\n}\n");
}

static void emit_jsonl(const tmt_result_list *results, FILE *out) {
  for (size_t i = 0; i < results->count; i++) {
    if (results->items[i].unevaluated) continue;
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
    if (r->unevaluated || r->suppressed_by_baseline || !is_gap_verdict(r->verdict)) continue;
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

void tmt_report_emit_ex(const tmt_config *cfg, const tmt_result_list *results,
                        const tmt_report_meta *meta, FILE *out) {
  switch (cfg->format) {
    case TMT_FMT_JSON:  emit_json(results, meta, out); break;
    case TMT_FMT_JSONL: emit_jsonl(results, out); break;
    case TMT_FMT_SARIF: emit_sarif(results, out); break;
    case TMT_FMT_TEXT:
    default:            emit_text(results, meta, out); break;
  }
}

void tmt_report_emit(const tmt_config *cfg, const tmt_result_list *results, FILE *out) {
  tmt_report_emit_ex(cfg, results, NULL, out);
}
