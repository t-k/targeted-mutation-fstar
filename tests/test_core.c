/* Select the Linux feature macros before glibc sees any system header. */
#include "tmt_internal.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "tmt_simd_scan.h"
#include "tmt_c_probe.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static unsigned long test_pid(void) { return (unsigned long)GetCurrentProcessId(); }
#else
#include <sys/stat.h>
#include <unistd.h>
static unsigned long test_pid(void) { return (unsigned long)getpid(); }
#endif

/* Test-only destinations have no other writers after a case finishes. */
#define REMOVE_TEST_BASELINE(path) do { \
  char lock_path[TMT_MAX_PATH + 6]; \
  snprintf(lock_path, sizeof(lock_path), "%s.lock", (path)); \
  remove(lock_path); \
  remove(path); \
} while (0)

static void test_astra_review_regressions(void) {
  /* 1. Unsigned 64-bit probe preserves exact comparison semantics (UINT64_MAX > 0 must be true!) */
  assert(tmt_probe_cmp_u64_loc(0, "u64.fst", 1, 3, UINT64_MAX, 0ULL) == true);
  assert(tmt_probe_cmp_u64_loc(0, "u64.fst", 1, 1, 0ULL, UINT64_MAX) == true);

  assert(tmt_probe_sites[0].count == 2 && !tmt_probe_sites[0].rhs_const);
  tmt_probe_register_loc(1, "u64.fst", 2, 5, 0);
  assert(tmt_probe_cmp_u64_loc(1, "u64.fst", 2, 5, UINT64_MAX, UINT64_MAX));
  assert(tmt_probe_sites[1].count == 1 && !tmt_probe_sites[1].has_eq);
  assert(tmt_probe_cmp_u64_loc(2, "u64.fst", 3, 5, INT64_MAX, INT64_MAX));
  assert(tmt_probe_sites[2].count == 1 && tmt_probe_sites[2].has_eq);
  uint64_t high = (uint64_t)INT64_MAX + 1;
  assert(tmt_probe_cmp_u64_loc(3, "u64.fst", 4, 3, high, 0));
  assert(tmt_probe_cmp_u64_loc(TMT_MAX_SITES - 1, "u64.fst", 5, 1, 0, high));
  assert(tmt_probe_sites[3].count == 1 && !tmt_probe_sites[3].has_below);
  assert(tmt_probe_sites[3].rhs_const && tmt_probe_sites[3].last_rhs == 0);
  assert(tmt_probe_cmp_u64_loc(4, "u64.fst", 7, 3, high, INT64_MAX));
  assert(tmt_probe_cmp_u64_loc(4, "u64.fst", 7, 3, UINT64_MAX, INT64_MAX));
  assert(tmt_probe_sites[4].rhs_const && tmt_probe_sites[4].last_rhs == INT64_MAX);
  assert(!tmt_probe_sites[4].has_above && !tmt_probe_sites[4].has_eq);
  assert(tmt_probe_cmp_u64_loc(4, "u64.fst", 7, 3, high, 1));
  assert(tmt_probe_cmp_u64_loc(4, "u64.fst", 7, 3, high, INT64_MAX));
  assert(!tmt_probe_sites[4].rhs_const && tmt_probe_sites[4].count == 4);
  tmt_probe_register_loc(5, "u64.fst", 8, 3, 42);
  assert(tmt_probe_cmp_u64_loc(5, "u64.fst", 8, 3, high, 42));
  assert(tmt_probe_sites[5].rhs_const);
  assert(tmt_probe_cmp_u64_loc(5, "u64.fst", 8, 3, high, 0));
  assert(!tmt_probe_sites[5].rhs_const);
  assert(tmt_probe_sites[3].fst_line == 4 && tmt_probe_sites[1].fst_line == 2);
  assert(tmt_probe_sites[TMT_MAX_SITES - 1].count == 1 && !tmt_probe_sites[TMT_MAX_SITES - 1].has_above);
  assert(!tmt_probe_sites[TMT_MAX_SITES - 1].rhs_const);
  assert(tmt_probe_cmp_u64_loc(TMT_MAX_SITES - 1, "u64.fst", 5, 1, 0, 1));
  assert(!tmt_probe_sites[TMT_MAX_SITES - 1].rhs_const);
  assert(tmt_probe_cmp_u64_loc(TMT_MAX_SITES, "u64.fst", 6, 3, high, 0));

  /* 2. Multiline string in F* preserves line numbers for subsequent candidates */
  const char *ml =
    "module ML\n"
    "let s : string = \"line2\nline3\nline4\"\n"
    "let f (x:U32.t) : bool = U32.lt x 65535us\n";
  TmtPulseTypes_candidate out[16];
  memset(out, 0, sizeof(out));
  uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)ml, (uint32_t)strlen(ml), out, 16, false, false);
  bool saw_lt_line5 = false, saw_us_inc_rejected = false;
  for (uint32_t i = 0; i < n; i++) {
    if (out[i].rule_id == 1 && out[i].edit.line == 5) saw_lt_line5 = true;
    if (out[i].rule_id == 7 && out[i].repl_kind == 20) {
      char orig[64], repl[64];
      /* 65535us + 1 would overflow u16 -> must be rejected! */
      assert(!tmt_compute_replacement(&out[i], ml, strlen(ml), orig, sizeof(orig), repl, sizeof(repl)));
      saw_us_inc_rejected = true;
    }
  }
  assert(saw_lt_line5 && saw_us_inc_rejected);
  /* A selector hint must be tied to the exact edit, even for a stale candidate. */
  {
    char source[] = "let choose a b = if a >= b then a else b";
    tmt_file_index idx;
    assert(tmt_file_index_build(&idx, source, strlen(source)));
    n = TmtPulseExtractor_extract_fst((uint8_t *)source, (uint32_t)strlen(source), out, 16, false, false);
    assert(n == 1 && tmt_equal_endpoints(&idx, &out[0]));
    TmtPulseTypes_candidate candidate = out[0];
    candidate.edit.first++;
    assert(!tmt_equal_endpoints(&idx, &candidate));
    candidate = out[0];
    candidate.edit.last--;
    assert(!tmt_equal_endpoints(&idx, &candidate));
    candidate = out[0];
    candidate.edit.line = 0;
    assert(!tmt_equal_endpoints(&idx, &candidate));
    candidate.edit.line = (uint32_t)idx.line_count + 1;
    assert(!tmt_equal_endpoints(&idx, &candidate));
    memcpy(source, "fn ", 3);
    assert(!tmt_equal_endpoints(&idx, &out[0]));
    memcpy(source, "let", 3);
    char *binding = strchr(source, '=');
    *binding = ' ';
    assert(!tmt_equal_endpoints(&idx, &out[0]));
    *binding = '=';
    source[out[0].edit.first] = '!';
    assert(!tmt_equal_endpoints(&idx, &out[0]));
    tmt_file_index_free(&idx);
  }
  puts("PASS: Astra 6.2 regressions (u64 probe, multiline string line tracking, u16 max bound)");
}

static void test_simd_kernels(void) {
  /* Exhaustive 16-lane x 256-byte equivalence test against scalar reference */
  uint8_t buf[33];
  for (unsigned lane = 0; lane < 16; lane++) {
    for (unsigned b = 0; b < 256; b++) {
      memset(buf, 'a', sizeof(buf));
      buf[lane] = (uint8_t)b;
      size_t got_nl = tmt_simd_next_newline(buf, 32, 0);
      size_t exp_nl = (b == '\n') ? lane : 32;
      assert(got_nl == exp_nl);

      size_t got_c = tmt_simd_next_c_token(buf, 32, 0);
      bool is_c = (b == '\n' || b == '#' || b == '/' || b == '"' || b == '\'' ||
                   b == '{' || b == '}' || b == '-' || b == '<' || b == '>' ||
                   b == '=' || b == '!');
      size_t exp_c = is_c ? lane : 32;
      assert(got_c == exp_c);
    }
  }

  /* Multi-newline SIMD indexer check across 16-byte boundaries */
  const char *sample = "line1\nline2_long_0123456789\n\nline4\n";
  uint32_t starts[16];
  size_t cnt = tmt_simd_index_lines((const uint8_t *)sample, strlen(sample), starts, 16);
  assert(cnt == 5);
  assert(starts[0] == 0);
  assert(starts[1] == 6);
  assert(starts[2] == 28);
  assert(starts[3] == 29);
  assert(starts[4] == 35);
  puts("PASS: SIMD kernels (16-lane x 256-byte exhaustive equivalence)");
}

static void test_flip_involution(void) {
  for (uint32_t k = 1; k <= 18; k++) {
    uint32_t f = TmtPulseTypes_flip_kind(k);
    assert(f != 0 && f != k);
    assert(TmtPulseTypes_flip_kind(f) == k);
  }
  assert(TmtPulseTypes_flip_kind(0) == 0);
  assert(TmtPulseTypes_flip_kind(99) == 0);
  puts("PASS: flip_kind involution");
}

static void test_c_probe_scanner(void) {
  const char *c_src =
    "#include <stdio.h>\n"
    "// a < b in comment\n"
    "/* c >= d in block comment */\n"
    "bool f(int a, int b) {\n"
    "  const char *s = \"x <= y\";\n"
    "  int sh = a << 2;\n"
    "  int sr = b >> 1;\n"
    "  if (a >= 18 && b != 0) return a < b;\n"
    "  return a == b;\n"
    "}\n";
  TmtPulseTypes_span spans[32];
  uint8_t ops[32];
  memset(spans, 0, sizeof(spans));
  memset(ops, 0, sizeof(ops));
  uint32_t n = TmtPulseCProbe_scan_c_comparisons(
    (uint8_t *)c_src, (uint32_t)strlen(c_src), spans, ops, 32);
  /* Should find exactly 4 comparisons: >=, !=, <, == (ignoring #include <>, comments, strings, <<, >>) */
  assert(n == 4);
  assert(ops[0] == 4); /* >= */
  assert(ops[1] == 6); /* != */
  assert(ops[2] == 1); /* < */
  assert(ops[3] == 5); /* == */
  puts("PASS: TmtPulseCProbe_scan_c_comparisons");
}

static void run_lexer_pict_row(const char *lang, const char *region,
                               const char *construct, const char *ign) {
  const char *expr = "";
  uint32_t expect_rule = 0;
  if (strcmp(construct, "MachCmp") == 0) { expr = "U32.lt x 10ul"; expect_rule = 1; }
  else if (strcmp(construct, "InfixCmp") == 0) { expr = "x <= 10"; expect_rule = 2; }
  else if (strcmp(construct, "Equality") == 0) { expr = "x <> 0"; expect_rule = 3; }
  else if (strcmp(construct, "BoolOp") == 0) { expr = "a && b"; expect_rule = 4; }
  else if (strcmp(construct, "BoolLit") == 0) { expr = "true"; expect_rule = 5; }
  else if (strcmp(construct, "MachArith") == 0) { expr = "U32.add x 1ul"; expect_rule = 6; }
  else if (strcmp(construct, "IntLit") == 0) { expr = "42ul"; expect_rule = 7; }

  char src[1024];
  const char *hdr = (strcmp(lang, "Pulse") == 0) ? "module M\n#lang-pulse\n" : "module M\n";
  const char *prev_ign = (strcmp(ign, "PrevLine") == 0) ? "// tmt:ignore prev\n" : "";
  const char *same_ign = (strcmp(ign, "SameLine") == 0) ? " // tmt:ignore same" : "";

  bool expect_emit = false;
  if (strcmp(region, "FnBody") == 0) {
    snprintf(src, sizeof(src), "%sfn f (x:U32.t) requires pure True returns r:bool ensures pure True {\n%s  %s%s\n}\n",
             hdr, prev_ign, expr, same_ign);
    expect_emit = true;
  } else if (strcmp(region, "LetBody") == 0) {
    snprintf(src, sizeof(src), "%slet f (x:U32.t) : bool =\n%s  %s%s\n",
             hdr, prev_ign, expr, same_ign);
    expect_emit = true;
  } else if (strcmp(region, "Requires") == 0) {
    snprintf(src, sizeof(src), "%sfn f (x:U32.t) requires pure (%s) returns r:unit ensures pure True { () }\n",
             hdr, expr);
  } else if (strcmp(region, "Ensures") == 0) {
    snprintf(src, sizeof(src), "%sfn f (x:U32.t) requires pure True returns r:unit ensures pure (%s) { () }\n",
             hdr, expr);
  } else if (strcmp(region, "Invariant") == 0) {
    snprintf(src, sizeof(src), "%sfn f (x:U32.t) requires pure True returns r:unit ensures pure True {\n  while (cond)\n  invariant pure (%s)\n  { () }\n}\n",
             hdr, expr);
  } else if (strcmp(region, "Lemma") == 0) {
    snprintf(src, sizeof(src), "%slet lem (x:U32.t) : Lemma (ensures %s) = ()\n", hdr, expr);
  } else if (strcmp(region, "TypeDecl") == 0) {
    snprintf(src, sizeof(src), "%stype t = x:U32.t{%s}\n", hdr, expr);
  } else if (strcmp(region, "LineComment") == 0) {
    snprintf(src, sizeof(src), "%slet f (x:U32.t) : unit =\n  // %s\n  ()\n", hdr, expr);
  } else if (strcmp(region, "NestedBlockComment") == 0) {
    snprintf(src, sizeof(src), "%slet f (x:U32.t) : unit =\n  (* outer (* %s *) outer *)\n  ()\n", hdr, expr);
  } else if (strcmp(region, "StringLiteral") == 0) {
    snprintf(src, sizeof(src), "%slet f (x:U32.t) : string =\n  \"%s\"\n", hdr, expr);
  } else if (strcmp(region, "CharLiteral") == 0) {
    snprintf(src, sizeof(src), "%slet f (x:U32.t) : char =\n  'a'\n", hdr);
  } else if (strcmp(region, "TypeVar") == 0) {
    snprintf(src, sizeof(src), "%slet f (#a:'a) (x:int) : bool =\n%s  %s%s\n",
             hdr, prev_ign, expr, same_ign);
    expect_emit = true;
  }

  TmtPulseTypes_candidate out[64];
  memset(out, 0, sizeof(out));
  uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src), out, 64, false, false);

  bool found_rule = false;
  bool found_ignored = false;
  for (uint32_t i = 0; i < n; i++) {
    assert(out[i].edit.first < out[i].edit.last);
    assert(out[i].edit.last <= strlen(src));
    if (out[i].rule_id == expect_rule) {
      found_rule = true;
      if (out[i].ignored) found_ignored = true;
    }
  }

  if (expect_emit) {
    if (!found_rule) {
      fprintf(stderr, "FAIL expect_emit: %s / %s / %s / %s (n=%u)\n%s\n", lang, region, construct, ign, n, src);
      assert(found_rule);
    }
    if (strcmp(ign, "None") != 0) assert(found_ignored);
    else assert(!found_ignored);
  } else {
    if (found_rule) {
      fprintf(stderr, "FAIL unexpected emit: %s / %s / %s / %s (n=%u)\n%s\n", lang, region, construct, ign, n, src);
      assert(!found_rule);
    }
  }
}

static void test_pict_lexer(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[256];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */
  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char lang[32], reg[32], con[32], ign[32];
    if (sscanf(line, "%31s\t%31s\t%31s\t%31s", lang, reg, con, ign) == 4) {
      run_lexer_pict_row(lang, reg, con, ign);
      rows++;
    }
  }
  fclose(fp);
  assert(rows >= 12);
  printf("PASS: PICT lexer-extractor (%d rows verified)\n", rows);
}

static void test_pict_interval_verdict(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[256];
  assert(fgets(line, sizeof(line), fp) != NULL);
  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char op_s[16], eq_s[16], gb_s[16], ga_s[16], pr_s[16], tm_s[16];
    if (sscanf(line, "%15s\t%15s\t%15s\t%15s\t%15s\t%15s",
               op_s, eq_s, gb_s, ga_s, pr_s, tm_s) != 6) continue;

    uint32_t op = 1;
    if (strcmp(op_s, "LE") == 0) op = 2;
    else if (strcmp(op_s, "GT") == 0) op = 3;
    else if (strcmp(op_s, "GE") == 0) op = 4;

    int64_t k = 100;
    TmtPulseInterval_observation obs = {0};
    obs.has_eq = (strcmp(eq_s, "True") == 0);
    if (strcmp(gb_s, "Open") == 0) { obs.has_below = true; obs.max_below = 90; }
    else if (strcmp(gb_s, "Tight") == 0) { obs.has_below = true; obs.max_below = 99; }
    if (strcmp(ga_s, "Open") == 0) { obs.has_above = true; obs.min_above = 110; }
    else if (strcmp(ga_s, "Tight") == 0) { obs.has_above = true; obs.min_above = 101; }

    TmtPulseInterval_threshold_plan plan = TmtPulseInterval_synthesize_thresholds(op, k, obs);
    assert(plan.boundary_flip_diverges == obs.has_eq);
    if (op == 1 || op == 4) {
      if (strcmp(gb_s, "Open") == 0) { assert(plan.has_lower && plan.lower_threshold == 99 && plan.lower_witness == 99); }
      if (strcmp(gb_s, "Tight") == 0) { assert(!plan.has_lower); }
    } else {
      if (strcmp(ga_s, "Open") == 0) { assert(plan.has_upper && plan.upper_threshold == 101 && plan.upper_witness == 101); }
      if (strcmp(ga_s, "Tight") == 0) { assert(!plan.has_upper); }
    }

    bool timed_out = (strcmp(pr_s, "Timeout") == 0);
    bool proof_passed = (strcmp(pr_s, "Passed") == 0);
    bool test_ran = (strcmp(tm_s, "ProofOnly") != 0);
    bool test_failed = (strcmp(tm_s, "TestFailed") == 0);
    bool has_trace = test_ran && !test_failed;
    bool reached = has_trace;
    bool diverged = plan.boundary_flip_diverges;
    bool has_witness = !diverged;

    uint8_t v = TmtPulseTypes_classify_verdict(
      false, timed_out, proof_passed, test_ran, test_failed,
      has_trace, reached, diverged, has_witness);

    if (timed_out) assert(v == 7);
    else if (!proof_passed) assert(v == 1);
    else if (!test_ran || test_failed) assert(v == 2);
    else if (diverged) assert(v == 4);
    else assert(v == 3);
    rows++;
  }
  fclose(fp);
  assert(rows >= 6);
  printf("PASS: PICT interval-verdict (%d rows verified)\n", rows);
}

static void test_decl_modifiers_and_long_finding_id(void) {
  /* Regression test: `private let` and `inline_for_extraction let` bodies are extracted,
     while their signatures and `ghost fn` are skipped! */
  const char *src =
    "module ModTest\n#lang-pulse\n"
    "private let helper (x:U32.t{U32.v x <= 10}) : bool =\n"
    "  U32.lt x 5ul\n"
    "inline_for_extraction let fast_inc (x:U32.t) : U32.t =\n"
    "  U32.add x 1ul\n"
    "ghost fn g (x:U32.t) requires pure True returns r:unit ensures pure True { () }\n";
  TmtPulseTypes_candidate out[32];
  memset(out, 0, sizeof(out));
  uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src), out, 32, false, false);
  bool saw_lt = false, saw_add = false, saw_sig_le = false;
  for (uint32_t i = 0; i < n; i++) {
    if (out[i].rule_id == 1 && out[i].orig_kind == 1) saw_lt = true;
    if (out[i].rule_id == 6 && out[i].orig_kind == 11) saw_add = true;
    if (out[i].rule_id == 2 && out[i].edit.line == 3) saw_sig_le = true;
  }
  assert(saw_lt && saw_add && !saw_sig_le);

  /* Regression test: finding ID over >600-byte path must not read past buffer */
  char long_path[700];
  memset(long_path, 'a', sizeof(long_path) - 5);
  memcpy(long_path + sizeof(long_path) - 5, ".fst", 5);
  char id1[128], id2[128];
  tmt_make_finding_id(long_path, &out[0], "lt", "lte", id1, sizeof(id1));
  long_path[650] = 'b';
  tmt_make_finding_id(long_path, &out[0], "lt", "lte", id2, sizeof(id2));
  assert(strncmp(id1, "tmt-", 4) == 0);
  assert(strcmp(id1, id2) != 0);
  puts("PASS: decl modifiers (private/inline_for_extraction) & long finding ID");
}

static void test_pulsec_dogfood_regressions(void) {
  /* 1. `let rec` with `(#frame:slprop)` parameter MUST be extracted; `: slprop` return MUST be skipped!
     2. Pulse `fold (...)` statement inside `fn` MUST be skipped!
     3. `--include-specs` MUST NOT mutate `module U8 = FStar.UInt8`! */
  const char *src =
    "module PulsecReg\n#lang-pulse\n"
    "module U32 = FStar.UInt32\n"
    "let ready (x:U32.t) : slprop = pure (U32.lt x 10ul)\n"
    "let rec scan (x:U32.t) (#frame:slprop) : Tot bool =\n"
    "  U32.lt x 5ul\n"
    "fn step (x:U32.t) requires pure True returns r:U32.t ensures pure True {\n"
    "  fold (ready 0ul);\n"
    "  U32.add x 1ul\n"
    "}\n";
  TmtPulseTypes_candidate out[64];
  memset(out, 0, sizeof(out));
  uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src), out, 64, false, false);
  bool saw_ready = false, saw_scan_lt = false, saw_fold_lit = false, saw_add = false;
  for (uint32_t i = 0; i < n; i++) {
    if (out[i].edit.line == 4) saw_ready = true;
    if (out[i].edit.line == 6 && out[i].rule_id == 1) saw_scan_lt = true;
    if (out[i].edit.line == 8) saw_fold_lit = true;
    if (out[i].edit.line == 9 && out[i].rule_id == 6) saw_add = true;
  }
  assert(!saw_ready && saw_scan_lt && !saw_fold_lit && saw_add);

  /* With include_specs=true, `module U32 = FStar.UInt32` (line 3) must NOT emit `=` -> `<>` */
  uint32_t n_spec = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src), out, 64, true, false);
  for (uint32_t i = 0; i < n_spec; i++) {
    assert(!(out[i].edit.line == 3 && out[i].rule_id == 3));
  }

  /* Verify targeted (rules 9-12) and full (rules 13-18) rules! */
  const char *rich =
    "module Rich\n#lang-pulse\n"
    "let f (a b:U32.t) (xs:list int) : option int =\n"
    "  if (not (U32.lt a 10ul) && a = b) then\n"
    "    let m = min 1 2 + List.hd xs in\n"
    "    Some m\n"
    "  else None\n";
  uint32_t n_tgt = TmtPulseExtractor_extract_fst((uint8_t *)rich, (uint32_t)strlen(rich), out, 64, false, false);
  bool saw_not = false, saw_some = false, saw_min = false, saw_hd = false;
  for (uint32_t i = 0; i < n_tgt; i++) {
    if (out[i].rule_id == 9) saw_not = true;
    if (out[i].rule_id == 10) saw_some = true;
    if (out[i].rule_id == 11) saw_min = true;
    if (out[i].rule_id == 12) saw_hd = true;
    assert(out[i].rule_id <= 12);
  }
  assert(saw_not && saw_some && saw_min && saw_hd);

  uint32_t n_full = TmtPulseExtractor_extract_fst((uint8_t *)rich, (uint32_t)strlen(rich), out, 64, false, true);
  bool saw_cmp_neg = false, saw_infix_arith = false, saw_zero = false, saw_if_neg = false, saw_bool_rhs = false;
  for (uint32_t i = 0; i < n_full; i++) {
    if (out[i].rule_id == 13) saw_cmp_neg = true;
    if (out[i].rule_id == 15) saw_infix_arith = true;
    if (out[i].rule_id == 16) saw_zero = true;
    if (out[i].rule_id == 17) saw_if_neg = true;
    if (out[i].rule_id == 18) saw_bool_rhs = true;
  }
  assert(saw_cmp_neg && saw_infix_arith && saw_zero && saw_if_neg && saw_bool_rhs);
  puts("PASS: pulsec dogfood regressions & all 18 targeted+full mutation rules");
}

static void test_v030_dogfood_features(const char *tsv_path) {
  /* 1. Direct unit tests for glob matching & --exclude */
  assert(tmt_glob_match("*.fst", "Foo.fst"));
  assert(!tmt_glob_match("*.fst", "dir/Foo.fst"));
  assert(tmt_glob_match("**/*.fst", "Foo.fst"));
  assert(tmt_glob_match("**/*.fst", "a/b/Foo.fst"));
  assert(tmt_glob_match("fixtures/*", "fixtures/Demo.fst"));
  assert(!tmt_glob_match("fixtures/*", "src/Demo.fst"));
  assert(tmt_glob_match("Demo?.fst", "Demo1.fst"));
  assert(!tmt_glob_match("Demo?.fst", "Demo12.fst"));

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  tmt_config_init(cfg);
  snprintf(cfg->exclude_patterns[cfg->exclude_pattern_count++], TMT_MAX_PATH, "*_Sample.fst");
  snprintf(cfg->exclude_patterns[cfg->exclude_pattern_count++], TMT_MAX_PATH, "fixtures/**");
  assert(tmt_path_excluded(cfg, "src/Foo_Sample.fst", "src/Foo_Sample.fst"));
  assert(tmt_path_excluded(cfg, "fixtures/a/B.fst", "fixtures/a/B.fst"));
  assert(!tmt_path_excluded(cfg, "src/Real.fst", "src/Real.fst"));
  free(cfg);

  /* 2. Rule-scoped tmt:ignore[rule] tests (same-line, prev-line, block comment, multiline block, malformed, unscoped) */
  const char *ign_src =
    "module IgnTest\n"
    "let f (x:int) : bool =\n"
    "  x < 10 && true // tmt:ignore[infix-cmp-boundary] boundary only\n"
    "let g (x:int) : bool =\n"
    "  // tmt:ignore[boolean-op-swap/v1, boolean-literal-flip] multi\n"
    "  x < 10 && true\n"
    "let h (x:int) : bool =\n"
    "  x < 10 && true (* tmt:ignore[infix-cmp-boundary] block *)\n"
    "let u (x:int) : bool =\n"
    "  x < 10 && true // tmt:ignore all\n"
    "let ml (x:int) : bool =\n"
    "  x < 10 && true (*\n"
    "    tmt:ignore[infix-cmp-boundary] multiline\n"
    "  *)\n"
    "let bad (x:int) : bool =\n"
    "  x < 10 && true // tmt:ignore[infix-cmp-boundary\n";
  tmt_file_index fidx;
  assert(tmt_file_index_build(&fidx, ign_src, strlen(ign_src)));
  /* Line 3: infix-cmp-boundary (rule 2) ignored, boolean-op-swap (rule 4) NOT ignored */
  assert(tmt_ignore_matches_rule(&fidx, 3, 2));
  assert(!tmt_ignore_matches_rule(&fidx, 3, 4));
  /* Line 6 (prev-line comment on line 5): rules 4 and 5 ignored, rule 2 NOT ignored */
  assert(!tmt_ignore_matches_rule(&fidx, 6, 2));
  assert(tmt_ignore_matches_rule(&fidx, 6, 4));
  assert(tmt_ignore_matches_rule(&fidx, 6, 5));
  /* Line 8 (block comment): rule 2 ignored, rule 4 NOT ignored */
  assert(tmt_ignore_matches_rule(&fidx, 8, 2));
  assert(!tmt_ignore_matches_rule(&fidx, 8, 4));
  /* Line 10 (unscoped): all rules ignored */
  assert(tmt_ignore_matches_rule(&fidx, 10, 2));
  assert(tmt_ignore_matches_rule(&fidx, 10, 4));
  /* Line 12 (multiline block comment): rule 2 ignored, rule 4 NOT ignored */
  assert(tmt_ignore_matches_rule(&fidx, 12, 2));
  assert(!tmt_ignore_matches_rule(&fidx, 12, 4));
  /* Line 16 (malformed unclosed bracket): must NOT widen to unscoped ignore */
  assert(!tmt_ignore_matches_rule(&fidx, 16, 2));
  assert(!tmt_ignore_matches_rule(&fidx, 16, 4));
  tmt_file_index_free(&fidx);

  /* 2b. --kill-grace CLI validation */
  {
    tmt_config *vcfg = (tmt_config *)calloc(1, sizeof(tmt_config));
    assert(vcfg != NULL);
    tmt_config_init(vcfg);
    char verr[128] = "";
    char *bad1[] = {"tmfstar", "--kill-grace", "-1", NULL};
    assert(!tmt_config_parse_args(vcfg, 3, bad1, verr, sizeof(verr)));
    char *bad2[] = {"tmfstar", "--kill-grace", "abc", NULL};
    assert(!tmt_config_parse_args(vcfg, 3, bad2, verr, sizeof(verr)));
    char *good[] = {"tmfstar", "--kill-grace", "5", NULL};
    assert(tmt_config_parse_args(vcfg, 3, good, verr, sizeof(verr)));
    assert(vcfg->kill_grace_sec == 5);
    char *workers[] = {"tmfstar", "-j2", NULL};
    assert(tmt_config_parse_args(vcfg, 2, workers, verr, sizeof(verr)));
    assert(vcfg->concurrency == 2);
    workers[1] = "-j4294967296";
    assert(!tmt_config_parse_args(vcfg, 2, workers, verr, sizeof(verr)));
    free(vcfg);
  }

  /* 2c. Rich baseline Unicode escape + >255-byte reason preservation */
  {
    const char *td = getenv("TEMP");
    if (!td || !td[0]) td = getenv("TMP");
    if (!td || !td[0]) td = "/tmp";
    char upath[256];
    snprintf(upath, sizeof(upath), "%s/tmt-pulse-unicode-%lu.json", td, test_pid());
    char long_pad[320];
    memset(long_pad, 'x', 300);
    long_pad[300] = '\0';
    char json_in[768];
    snprintf(json_in, sizeof(json_in),
             "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-aabbccddeeff0011\","
             "\"reason\":\"\\u65e5\\u672c\\u8a9e-%s\"}]}\n", long_pad);
    assert(tmt_write_file(upath, json_in, strlen(json_in)));
    tmt_trial_result uitem;
    memset(&uitem, 0, sizeof(uitem));
    snprintf(uitem.mutant.finding_id, sizeof(uitem.mutant.finding_id), "tmt-aabbccddeeff0011");
    snprintf(uitem.mutant.canonical_file, sizeof(uitem.mutant.canonical_file), "src/U.fst");
    uitem.mutant.cand.edit.line = 1;
    uitem.mutant.cand.rule_id = 2;
    snprintf(uitem.mutant.original_text, sizeof(uitem.mutant.original_text), "<");
    snprintf(uitem.mutant.replacement_text, sizeof(uitem.mutant.replacement_text), "<=");
    uitem.verdict = 2;
    tmt_result_list url = { &uitem, 1, 1 };
    assert(tmt_baseline_save(upath, &url, NULL, 0));
    tmt_baseline_entry uloaded[2];
    size_t ucnt = 0;
    assert(tmt_baseline_load(upath, uloaded, &ucnt, 2));
    assert(ucnt == 1 && uloaded[0].reason != NULL);
    /* "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e-" (10 bytes) + 300 'x' = 310 bytes */
    assert(strlen(uloaded[0].reason) == 310);
    assert(memcmp(uloaded[0].reason, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e-", 10) == 0);
    tmt_baseline_free(uloaded, ucnt);
    REMOVE_TEST_BASELINE(upath);
  }

  /* 3. Graceful SIGTERM before SIGKILL on timeout (POSIX) */
#ifndef _WIN32
  {
    char marker[256];
    snprintf(marker, sizeof(marker), "/tmp/tmt-pulse-grace-test-%lu.marker", test_pid());
    remove(marker);
    bool to = false;
    char cmd[384];
    snprintf(cmd, sizeof(cmd),
             "trap 'echo cleaned > %s; exit 0' TERM; while true; do sleep 1; done",
             marker);
    int rc = tmt_run_shell_timeout(cmd, NULL, NULL, NULL, 1, 2, &to);
    assert(to && rc == 124);
    assert(tmt_file_exists(marker));
    remove(marker);
  }
#endif

  /* 4. PICT dogfood-features matrix (baseline formats, reason preservation, checkpoint mismatch) */
  if (tsv_path && tmt_file_exists(tsv_path)) {
    FILE *fp = fopen(tsv_path, "r");
    assert(fp != NULL);
    char line[256];
    assert(fgets(line, sizeof(line), fp) != NULL);
    int rows = 0;
    while (fgets(line, sizeof(line), fp)) {
      char ig[32], cs[32], bf[32], ep[32], cp[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s", ig, cs, bf, ep, cp) != 5) continue;

      /* Verify ignore directive + comment style */
      char src[512];
      const char *dir = "tmt:ignore";
      if (strcmp(ig, "ScopedMatch") == 0) dir = "tmt:ignore[infix-cmp-boundary]";
      else if (strcmp(ig, "ScopedNoMatch") == 0) dir = "tmt:ignore[boolean-op-swap]";
      else if (strcmp(ig, "ScopedMulti") == 0) dir = "tmt:ignore[boolean-op-swap, infix-cmp-boundary/v1]";
      if (strcmp(cs, "LineSame") == 0) {
        snprintf(src, sizeof(src), "module M\nlet f (x:int) : bool = x < 10 // %s\n", dir);
      } else if (strcmp(cs, "LinePrev") == 0) {
        snprintf(src, sizeof(src), "module M\n// %s\nlet f (x:int) : bool = x < 10\n", dir);
      } else {
        snprintf(src, sizeof(src), "module M\nlet f (x:int) : bool = x < 10 (* %s *)\n", dir);
      }
      tmt_file_index idx;
      assert(tmt_file_index_build(&idx, src, strlen(src)));
      uint32_t target_line = (strcmp(cs, "LinePrev") == 0) ? 3 : 2;
      bool matched = tmt_ignore_matches_rule(&idx, target_line, 2);
      if (strcmp(ig, "ScopedNoMatch") == 0) assert(!matched);
      else assert(matched);
      tmt_file_index_free(&idx);

      /* Verify baseline load/save + reason preservation */
      const char *tmp_dir = getenv("TEMP");
      if (!tmp_dir || !tmp_dir[0]) tmp_dir = getenv("TMP");
      if (!tmp_dir || !tmp_dir[0]) tmp_dir = "/tmp";
      char bpath[256];
      snprintf(bpath, sizeof(bpath), "%s/tmt-pulse-pict-base-%lu-%d.json", tmp_dir, test_pid(), rows);
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-1122334455667788");
      snprintf(item.mutant.canonical_file, sizeof(item.mutant.canonical_file), "src/A.fst");
      item.mutant.cand.edit.line = 10;
      item.mutant.cand.rule_id = 2;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), "<");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), "<=");
      item.verdict = 2;
      tmt_result_list rl = { &item, 1, 1 };

      if (strcmp(bf, "LegacyIds") == 0) {
        const char *leg = "{\"schemaVersion\": 1, \"findings\": [\"tmt-1122334455667788\"]}\n";
        assert(tmt_write_file(bpath, leg, strlen(leg)));
      } else if (strcmp(bf, "RichObjects") == 0) {
        remove(bpath);
        assert(tmt_baseline_save(bpath, &rl, NULL, 0));
      } else {
        const char *rich =
          "{\"schemaVersion\": 1, \"findings\": ["
          "{\"id\": \"tmt-1122334455667788\", \"file\": \"src/A.fst\", \"line\": 10, "
          "\"rule\": \"infix-cmp-boundary/v1\", \"original\": \"<\", \"replacement\": \"<=\", "
          "\"reason\": \"equivalent bound\"}"
          "]}\n";
        assert(tmt_write_file(bpath, rich, strlen(rich)));
        assert(tmt_baseline_save(bpath, &rl, NULL, 0));
      }
      tmt_baseline_entry loaded[4];
      size_t lcnt = 0;
      assert(tmt_baseline_load(bpath, loaded, &lcnt, 4));
      assert(lcnt == 1 && strcmp(loaded[0].id, "tmt-1122334455667788") == 0);
      if (strcmp(bf, "RichPreserveReason") == 0) {
        assert(loaded[0].reason && strcmp(loaded[0].reason, "equivalent bound") == 0);
      }
      tmt_baseline_free(loaded, lcnt);
      REMOVE_TEST_BASELINE(bpath);

      /* Verify exclude pattern */
      tmt_config *ecfg = (tmt_config *)calloc(1, sizeof(tmt_config));
      assert(ecfg != NULL);
      tmt_config_init(ecfg);
      if (strcmp(ep, "BasenameGlob") == 0) {
        snprintf(ecfg->exclude_patterns[ecfg->exclude_pattern_count++], TMT_MAX_PATH, "*Demo.fst");
        assert(tmt_path_excluded(ecfg, "fixtures/ThresholdDemo.fst", "fixtures/ThresholdDemo.fst"));
      } else if (strcmp(ep, "DirDoubleStar") == 0) {
        snprintf(ecfg->exclude_patterns[ecfg->exclude_pattern_count++], TMT_MAX_PATH, "fixtures/**");
        assert(tmt_path_excluded(ecfg, "fixtures/ThresholdDemo.fst", "fixtures/ThresholdDemo.fst"));
      } else if (strcmp(ep, "NonMatching") == 0) {
        snprintf(ecfg->exclude_patterns[ecfg->exclude_pattern_count++], TMT_MAX_PATH, "other/**");
        assert(!tmt_path_excluded(ecfg, "fixtures/ThresholdDemo.fst", "fixtures/ThresholdDemo.fst"));
      } else {
        assert(!tmt_path_excluded(ecfg, "fixtures/ThresholdDemo.fst", "fixtures/ThresholdDemo.fst"));
      }
      free(ecfg);

      /* Verify checkpoint mismatch counting */
      char cpath[256];
      snprintf(cpath, sizeof(cpath), "%s/tmt-pulse-pict-cp-%lu-%d.jsonl", tmp_dir, test_pid(), rows);
      const char *ctx_val = (strcmp(cp, "Match") == 0) ? "aaaa111122223333" : "deadbeefcafebabe";
      remove(cpath);
      assert(tmt_checkpoint_append(cpath, ctx_val, &item));
      tmt_result_list cp_done = {0};
      size_t mm = 0;
      assert(tmt_checkpoint_load(cpath, "aaaa111122223333", &cp_done, &mm));
      if (strcmp(cp, "Match") == 0) {
        assert(cp_done.count == 1 && mm == 0);
      } else {
        assert(cp_done.count == 0 && mm == 1);
      }
      free(cp_done.items);
      remove(cpath);

      rows++;
    }
    fclose(fp);
    assert(rows >= 12);
    printf("PASS: PICT dogfood-features (%d rows verified + SIGTERM kill-grace)\n", rows);
  } else {
    puts("PASS: v0.3.0 dogfood features (glob, scoped ignore, SIGTERM kill-grace)");
  }
}

static void test_v040_dogfood_fixes(const char *tsv_path) {
  /* 1. ISSUE-006: all 4 F* machine-int syntax forms extracted by verified core */
  const char *syntax_src =
    "module SyntaxForms\n"
    "module Money = FStar.UInt32\n"
    "module Alias2 = Money\n"
    "open FStar.UInt32\n"
    "let qualified (a: Money.t) : Tot bool =\n"
    "  FStar.UInt32.gte a 5000ul\n"
    "let aliased (a: Money.t) : Tot bool =\n"
    "  Money.gte a 5000ul\n"
    "let chained (a: Money.t) : Tot bool =\n"
    "  Alias2.lte a 5000ul\n"
    "let opened (a: Money.t) : Tot bool =\n"
    "  gte a 5000ul\n"
    "module U32 = FStar.UInt32\n"
    "let conventional (a: U32.t) : Tot bool =\n"
    "  U32.gte a 5000ul\n";
  TmtPulseTypes_candidate cands[64];
  uint32_t n = TmtPulseExtractor_extract_fst(
    (uint8_t *)syntax_src, (uint32_t)strlen(syntax_src), cands, 64, false, false);
  uint32_t cmp_count = 0;
  for (uint32_t i = 0; i < n; i++) {
    if (cands[i].rule_id == 1) cmp_count++;
  }
  assert(cmp_count == 5);

  /* 2. Typo suggestion for unknown rule names */
  const char *sugg = tmt_suggest_rule_name("mach-cmp-boundry");
  assert(sugg != NULL && strcmp(sugg, "mach-cmp-boundary/v1") == 0);
  const char *sugg2 = tmt_suggest_rule_name("boolean-op-swp/v1");
  assert(sugg2 != NULL && strcmp(sugg2, "boolean-op-swap/v1") == 0);
  assert(tmt_suggest_rule_name("totally-unrelated-xyz") == NULL);

  /* 3. Partial-scope baseline merge preserves out-of-scope entries and reasons */
  const char *td = getenv("TEMP");
  if (!td || !td[0]) td = getenv("TMP");
  if (!td || !td[0]) td = "/tmp";
  char bpath[256];
  snprintf(bpath, sizeof(bpath), "%s/tmt-pulse-merge-%lu.json", td, test_pid());
  const char *seed_json =
    "{\n"
    "  \"schemaVersion\": 1,\n"
    "  \"findings\": [\n"
    "    {\"id\": \"tmt-1111111111111111\", \"file\": \"src/A.fst\", \"line\": 10, \"rule\": \"mach-cmp-boundary/v1\", \"original\": \"gte\", \"replacement\": \"gt\", \"reason\": \"reason A\"},\n"
    "    {\"id\": \"tmt-2222222222222222\", \"file\": \"src/B.fst\", \"line\": 20, \"rule\": \"infix-cmp-boundary/v1\", \"original\": \"<\", \"replacement\": \"<=\", \"reason\": \"reason B\"}\n"
    "  ]\n"
    "}\n";
  assert(tmt_write_file(bpath, seed_json, strlen(seed_json)));
  tmt_trial_result one_res;
  memset(&one_res, 0, sizeof(one_res));
  snprintf(one_res.mutant.finding_id, sizeof(one_res.mutant.finding_id), "tmt-1111111111111111");
  snprintf(one_res.mutant.canonical_file, sizeof(one_res.mutant.canonical_file), "src/A.fst");
  one_res.mutant.cand.edit.line = 10;
  one_res.mutant.cand.rule_id = 1;
  snprintf(one_res.mutant.original_text, sizeof(one_res.mutant.original_text), "gte");
  snprintf(one_res.mutant.replacement_text, sizeof(one_res.mutant.replacement_text), "gt");
  one_res.verdict = 2;
  tmt_result_list one_rl = { &one_res, 1, 1 };
  size_t preserved = 0, removed = 0;
  assert(tmt_baseline_save_ex(bpath, &one_rl, NULL, 0, true, &preserved, &removed));
  assert(preserved == 1 && removed == 0);
  tmt_baseline_entry loaded[4];
  size_t lcnt = 0;
  assert(tmt_baseline_load(bpath, loaded, &lcnt, 4));
  assert(lcnt == 2);
  bool saw_a = false, saw_b = false;
  for (size_t i = 0; i < lcnt; i++) {
    if (strcmp(loaded[i].id, "tmt-1111111111111111") == 0 && strcmp(loaded[i].reason, "reason A") == 0) saw_a = true;
    if (strcmp(loaded[i].id, "tmt-2222222222222222") == 0 && strcmp(loaded[i].reason, "reason B") == 0) saw_b = true;
  }
  assert(saw_a && saw_b);
  tmt_baseline_free(loaded, lcnt);

  /* Empty scope with merge_out_of_scope=true must keep both entries */
  tmt_result_list empty_rl = { NULL, 0, 0 };
  assert(tmt_baseline_save_ex(bpath, &empty_rl, NULL, 0, true, &preserved, &removed));
  assert(preserved == 2 && removed == 0);
  assert(tmt_baseline_load(bpath, loaded, &lcnt, 4));
  assert(lcnt == 2);
  tmt_baseline_free(loaded, lcnt);

  /* Inconclusive timeout verdict must NOT delete an existing baseline entry */
  tmt_trial_result to_res = one_res;
  to_res.verdict = 7;
  tmt_result_list to_rl = { &to_res, 1, 1 };
  assert(tmt_baseline_save_ex(bpath, &to_rl, NULL, 0, true, &preserved, &removed));
  assert(preserved == 2 && removed == 0);
  assert(tmt_baseline_load(bpath, loaded, &lcnt, 4));
  assert(lcnt == 2);
  tmt_baseline_free(loaded, lcnt);

  /* Explicit replace (merge_out_of_scope=false) clears out-of-scope entries */
  assert(tmt_baseline_save_ex(bpath, &one_rl, NULL, 0, false, &preserved, &removed));
  assert(preserved == 0 && removed == 1);
  assert(tmt_baseline_load(bpath, loaded, &lcnt, 4));
  assert(lcnt == 1);
  tmt_baseline_free(loaded, lcnt);
  REMOVE_TEST_BASELINE(bpath);

  /* 4. Workspace test input hash changes on C test edit and ignores checkpoint/baseline outputs */
  char wdir[256];
  snprintf(wdir, sizeof(wdir), "%s/tmt-pulse-hash-%lu", td, test_pid());
  tmt_rm_rf(wdir);
  assert(tmt_mkdir_p(wdir));
  char ctest[300], cpfile[300], basefile[300];
  snprintf(ctest, sizeof(ctest), "%s/check.c", wdir);
  snprintf(cpfile, sizeof(cpfile), "%s/run.jsonl", wdir);
  snprintf(basefile, sizeof(basefile), "%s/base.json", wdir);
  assert(tmt_write_file(ctest, "int main(void){return 0;}\n", 26));
  uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), wdir, cpfile, basefile, NULL);
  assert(tmt_write_file(cpfile, "{\"ctx\":\"abc\"}\n", 14));
  assert(tmt_write_file(basefile, "{\"findings\":[]}\n", 16));
  uint64_t h2 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), wdir, cpfile, basefile, NULL);
  assert(h1 == h2); /* Writing own checkpoint/baseline outputs must NOT invalidate hash */
  assert(tmt_write_file(ctest, "int main(void){return 1;}\n", 26));
  uint64_t h3 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), wdir, cpfile, basefile, NULL);
  assert(h1 != h3); /* Editing C test MUST change hash */
  tmt_rm_rf(wdir);

  /* 5. Verify PICT v040-dogfood matrix file parses and exercises all syntax forms */
  if (tsv_path && tmt_file_exists(tsv_path)) {
    FILE *fp = fopen(tsv_path, "r");
    assert(fp != NULL);
    char line[256];
    assert(fgets(line, sizeof(line), fp) != NULL);
    int rows = 0;
    while (fgets(line, sizeof(line), fp)) {
      char sf[32], lf[32], sel[32], bu[32], cs[32], cg[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s\t%31s", sf, lf, sel, bu, cs, cg) != 6) continue;
      const char *snippet =
        (strcmp(sf, "QualifiedFStar") == 0) ? "module M\nlet f (x:FStar.UInt32.t) : bool = FStar.UInt32.gte x 5ul\n" :
        (strcmp(sf, "CustomAlias") == 0)    ? "module M\nmodule Money = FStar.UInt32\nlet f (x:Money.t) : bool = Money.gte x 5ul\n" :
        (strcmp(sf, "OpenedMod") == 0)      ? "module M\nopen FStar.UInt32\nlet f (x:t) : bool = gte x 5ul\n" :
                                              "module M\nmodule U32 = FStar.UInt32\nlet f (x:U32.t) : bool = U32.gte x 5ul\n";
      TmtPulseTypes_candidate out[16];
      uint32_t cn = TmtPulseExtractor_extract_fst((uint8_t *)snippet, (uint32_t)strlen(snippet), out, 16, false, false);
      bool saw_cmp = false;
      for (uint32_t i = 0; i < cn; i++) { if (out[i].rule_id == 1) saw_cmp = true; }
      assert(saw_cmp);
      rows++;
    }
    fclose(fp);
    assert(rows >= 20);
    printf("PASS: PICT v040-dogfood (%d rows + syntax forms + baseline merge + workspace hash)\n", rows);
  } else {
    puts("PASS: v0.4.0 dogfood fixes (syntax forms, rule suggestions, baseline merge, workspace hash)");
  }
}

static void test_v050_dogfood_fixes(const char *tsv_path) {
  const char *td = getenv("TMPDIR");
  if (!td || !td[0]) td = getenv("TEMP");
  if (!td || !td[0]) td = getenv("TMP");
  if (!td || !td[0]) td = "/tmp";

  /* 1. Candidate-scoped tmt:ignore[rule@col], tmt:ignore[rule:repl], and invalid directive warnings */
  const char *src =
    "module M\n"
    "let f (a b: int) : bool = a < 10 && b < 20 // tmt:ignore[infix-cmp-boundary@29]\n"
    "let g (x: int) : bool = x >= 18 // tmt:ignore[int-literal-threshold:17]\n"
    "let h (x: int) : bool = x >= 18 // tmt:ignore[no-such-rule]\n"
    "let k (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary\n";
  tmt_file_index fidx;
  assert(tmt_file_index_build(&fidx, src, strlen(src)));
  /* Line 2: @29 matches col 29, does not match col 39 */
  assert(tmt_ignore_matches_candidate(&fidx, 2, 29, 2, "<="));
  assert(!tmt_ignore_matches_candidate(&fidx, 2, 39, 2, "<="));
  assert(!tmt_ignore_matches_candidate(&fidx, 2, 29, 4, "||"));
  /* Line 3: :17 matches replacement "17", does not match "19" */
  assert(tmt_ignore_matches_candidate(&fidx, 3, 30, 7, "17"));
  assert(!tmt_ignore_matches_candidate(&fidx, 3, 30, 7, "19"));
  /* Warnings: line 4 unknown rule + line 5 unclosed bracket */
  char wpath[256];
  snprintf(wpath, sizeof(wpath), "%s/tmt-pulse-warn-%lu.txt", td, test_pid());
  FILE *wfp = fopen(wpath, "w");
  assert(wfp != NULL);
  size_t warns = tmt_warn_invalid_ignore_directives(&fidx, "test.fst", wfp);
  fclose(wfp);
  assert(warns == 2);
  size_t wlen = 0;
  char *wtxt = tmt_read_file(wpath, &wlen);
  assert(wtxt && strstr(wtxt, "unknown rule 'no-such-rule'") != NULL);
  assert(strstr(wtxt, "missing closing ']'") != NULL);
  free(wtxt);
  remove(wpath);
  tmt_file_index_free(&fidx);

  /* 2. --baseline-timeout and --report-only CLI parsing */
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  char err[256];
  char *good_args[] = {"tmfstar", "--baseline-timeout", "120", "--report-only", "--checkpoint", "cp.jsonl"};
  tmt_config_init(cfg);
  assert(tmt_config_parse_args(cfg, 6, good_args, err, sizeof(err)));
  assert(cfg->baseline_timeout_sec == 120);
  assert(cfg->report_only == true);

  char *bad_bt0[] = {"tmfstar", "--baseline-timeout", "0"};
  tmt_config_init(cfg);
  assert(!tmt_config_parse_args(cfg, 3, bad_bt0, err, sizeof(err)));

  char *bad_bt_str[] = {"tmfstar", "--baseline-timeout", "abc"};
  tmt_config_init(cfg);
  assert(!tmt_config_parse_args(cfg, 3, bad_bt_str, err, sizeof(err)));
  free(cfg);

#ifndef _WIN32
  /* 3. kill-grace escalation tracking: SIGTERM clean exit vs SIGKILL forced escalation */
  bool to1 = false, esc1 = false;
  int rc1 = tmt_run_shell_timeout_capture_ex("trap 'exit 0' TERM; sleep 10", NULL, NULL, NULL,
                                             1, 2, &to1, &esc1, NULL, 0);
  assert(to1 == true && rc1 == 124 && esc1 == false);

  bool to2 = false, esc2 = false;
  int rc2 = tmt_run_shell_timeout_capture_ex("trap '' TERM; sleep 10", NULL, NULL, NULL,
                                             1, 0, &to2, &esc2, NULL, 0);
  assert(to2 == true && rc2 == 124 && esc2 == true);
#endif

  /* 4. PICT v050-dogfood matrix (28 rows) */
  if (tsv_path && tmt_file_exists(tsv_path)) {
    FILE *fp = fopen(tsv_path, "r");
    assert(fp != NULL);
    char line[256];
    assert(fgets(line, sizeof(line), fp) != NULL);
    int rows = 0;
    while (fgets(line, sizeof(line), fp)) {
      char iq[32], kg[32], bt[32], rm[32], ck[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s", iq, kg, bt, rm, ck) != 5) continue;
      const char *snip =
        (strcmp(iq, "RuleOnly") == 0)          ? "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary]\n" :
        (strcmp(iq, "RuleAtColMatch") == 0)    ? "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary@13]\n" :
        (strcmp(iq, "RuleAtColMismatch") == 0) ? "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary@99]\n" :
        (strcmp(iq, "RuleReplMatch") == 0)     ? "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n" :
        (strcmp(iq, "RuleReplMismatch") == 0)  ? "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary:<=]\n" :
        (strcmp(iq, "UnknownRule") == 0)       ? "let f x = x >= 18 // tmt:ignore[bogus-rule]\n" :
                                                 "let f x = x >= 18 // tmt:ignore[infix-cmp-boundary\n";
      tmt_file_index idx;
      assert(tmt_file_index_build(&idx, snip, strlen(snip)));
      bool m = tmt_ignore_matches_candidate(&idx, 1, 13, 2, ">");
      if (strcmp(iq, "RuleOnly") == 0 || strcmp(iq, "RuleAtColMatch") == 0 || strcmp(iq, "RuleReplMatch") == 0) {
        assert(m == true);
      } else {
        assert(m == false);
      }
      size_t nw = tmt_warn_invalid_ignore_directives(&idx, "p.fst", NULL);
      if (strcmp(iq, "UnknownRule") == 0 || strcmp(iq, "MalformedBracket") == 0) {
        assert(nw == 1);
      } else {
        assert(nw == 0);
      }
      tmt_file_index_free(&idx);
      rows++;
    }
    fclose(fp);
    assert(rows >= 25);
    printf("PASS: PICT v050-dogfood (%d rows + @col/:repl ignore + warnings + graceEscalated)\n", rows);
  } else {
    puts("PASS: v0.5.0 dogfood fixes");
  }
}

static void test_v060_dogfood_fixes(const char *tsv_path) {
  /* 1. Unused tmt:ignore directive detection (without double-warning invalid directives) */
  const char *src_unused =
    "module UnusedIgn\n"
    "let f (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n"
    "let g (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:<=]\n"
    "let h (x: int) : int = x // tmt:ignore\n"
    "let k (x: int) : bool = x >= 18 // tmt:ignore[bogus-rule]\n"
    "let m (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary\n";
  TmtPulseTypes_candidate cands[64];
  uint32_t nc = TmtPulseExtractor_extract_fst((uint8_t *)src_unused, (uint32_t)strlen(src_unused),
                                              cands, 64, false, false);
  tmt_file_index fidx;
  assert(tmt_file_index_build(&fidx, src_unused, strlen(src_unused)));
  /* Lines 3 (wrong repl :<=) and 4 (no candidate) are unused; lines 5 and 6 are invalid (not double-warned) */
  size_t unused_w = tmt_warn_unused_ignore_directives(&fidx, "unused.fst", cands, nc,
                                                      src_unused, strlen(src_unused), NULL);
  assert(unused_w == 2);
  size_t invalid_w = tmt_warn_invalid_ignore_directives(&fidx, "unused.fst", NULL);
  assert(invalid_w == 2);
  tmt_file_index_free(&fidx);

  /* 2. --after-abnormal-exit CLI parsing + UTF-8 safe truncation + signal/crash rc classification */
  char jp[256];
  memset(jp, 0, sizeof(jp));
  for (int k = 0; k < 70; k++) memcpy(jp + k * 3, "\xe3\x81\x82", 3); /* 70 x 'あ' = 210 bytes */
  tmt_utf8_truncate_inplace(jp, 200);
  assert(strlen(jp) == 198); /* 66 * 3 = 198, never splits 3-byte UTF-8 char */
  assert((unsigned char)jp[197] == 0x82);

#ifndef _WIN32
  /* Direct execvp (F*): only negative signal codes (-1000-sig), NOT normal exit 134 */
  assert(tmt_rc_is_signal_or_crash(-1009) == true);
  assert(tmt_rc_is_signal_or_crash(134) == false);
  assert(tmt_rc_is_signal_or_crash(1) == false);
  assert(tmt_rc_is_signal_or_crash(127) == false);
  assert(tmt_rc_is_signal_or_crash(-1) == false);
  /* Shell-wrapped (--test-cmd): both direct signals and 128+sig child signal exits */
  assert(tmt_shell_rc_is_signal_or_crash(-1009) == true);
  assert(tmt_shell_rc_is_signal_or_crash(134) == true);
  assert(tmt_shell_rc_is_signal_or_crash(139) == true);
  assert(tmt_shell_rc_is_signal_or_crash(1) == false);
  assert(tmt_shell_rc_is_signal_or_crash(127) == false);
  assert(tmt_shell_rc_is_signal_or_crash(-1) == false);
#endif

  {
    tmt_config *trial = malloc(sizeof(*trial));
    assert(trial);
    tmt_config_init(trial);
    trial->test_mode = TMT_TEST_MUTANT_FILE;
    tmt_mutant m = {0};
    strcpy(m.file, "Demo.fst");
    m.cand.edit.last = 1;
    strcpy(m.replacement_text, "b");
    char worker[100], detail[128] = "unchanged";
    snprintf(worker, sizeof(worker), "build/layer2-%lu", test_pid());
    bool failed, timed_out;
#ifdef _WIN32
    strcpy(trial->test_cmd, "exit /b 9009");
#else
    strcpy(trial->test_cmd, "exit 127");
    g_tmt_interrupted = SIGTERM;
#endif
    assert(!tmt_c_run_test_cmd_on_mutant(trial, &m, "a", 1, worker, &failed, &timed_out,
                                         NULL, NULL, NULL, detail, sizeof(detail)));
#ifndef _WIN32
    g_tmt_interrupted = 0;
    assert(strcmp(detail, "unchanged") == 0);
#else
    assert(strstr(detail, "status 9009"));
#endif
    assert(!failed && !timed_out);
    tmt_rm_rf(worker);
    free(trial);
  }

  /* Inline trailing ignore on line 1 must not bleed into line 2 */
  const char *src_bleed =
    "let h (x: int) : int = x // tmt:ignore\n"
    "let k (x: int) : bool = x >= 18\n";
  tmt_file_index bidx;
  assert(tmt_file_index_build(&bidx, src_bleed, strlen(src_bleed)));
  assert(tmt_ignore_matches_candidate(&bidx, 2, 27, 2, ">") == false);
  tmt_file_index_free(&bidx);

  /* Preceding-line tmt:ignore shadowed by same-line non-matching directive must warn as unused */
  const char *src_shadow =
    "// tmt:ignore\n"
    "let k (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary@99]\n";
  TmtPulseTypes_candidate scands[16];
  uint32_t snc = TmtPulseExtractor_extract_fst((uint8_t *)src_shadow, (uint32_t)strlen(src_shadow),
                                               scands, 16, false, false);
  tmt_file_index sidx;
  assert(tmt_file_index_build(&sidx, src_shadow, strlen(src_shadow)));
  assert(tmt_warn_unused_ignore_directives(&sidx, "shadow.fst", scands, snc,
                                           src_shadow, strlen(src_shadow), NULL) == 2);
  tmt_file_index_free(&sidx);

  /* Invalid mid-string UTF-8 bytes are replaced with \ufffd by tmt_json_escape */
  {
    FILE *jf = tmpfile();
    assert(jf != NULL);
    const char bad_utf8[] = {'a', (char)0xFF, (char)0xE3, (char)0x81, 'b', '\0'};
    tmt_json_escape(jf, bad_utf8);
    rewind(jf);
    char jbuf[128] = "";
    size_t jn = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
    jbuf[jn] = '\0';
    fclose(jf);
    assert(strcmp(jbuf, "\"a\\ufffd\\ufffd\\ufffdb\"") == 0);
  }

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  tmt_config_init(cfg);
  char err[256] = "";
  char *argv_hook[] = {"tmfstar", "--after-abnormal-exit", "echo cleanup"};
  assert(tmt_config_parse_args(cfg, 3, argv_hook, err, sizeof(err)));
  assert(strcmp(cfg->after_abnormal_exit, "echo cleanup") == 0);

  /* 3. Unconditional graceExited & graceEscalated + evaluation state + baseline-failed JSON */
  cfg->format = TMT_FMT_JSON;
  tmt_trial_result item;
  memset(&item, 0, sizeof(item));
  snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-0000000000000001");
  snprintf(item.mutant.file, sizeof(item.mutant.file), "A.fst");
  snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
  snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
  item.mutant.cand.rule_id = 2;
  item.mutant.cand.edit.line = 1;
  item.mutant.cand.edit.col = 5;
  item.verdict = 1;

  tmt_result_list rl = { .items = &item, .count = 1, .capacity = 1 };
  tmt_report_meta meta;
  memset(&meta, 0, sizeof(meta));

  FILE *tmp = tmpfile();
  assert(tmp != NULL);
  tmt_report_emit_ex(cfg, &rl, &meta, tmp);
  rewind(tmp);
  char buf[4096];
  size_t nread = fread(buf, 1, sizeof(buf) - 1, tmp);
  buf[nread] = '\0';
  fclose(tmp);
  assert(strstr(buf, "\"evaluation\": \"complete\"") != NULL);
  assert(strstr(buf, "\"graceExited\": 0, \"graceEscalated\": 0") != NULL);

  /* Baseline-failed JSON report with timings */
  tmt_baseline_timing bts[2];
  memset(bts, 0, sizeof(bts));
  snprintf(bts[0].file, sizeof(bts[0].file), "A.fst");
  bts[0].duration_ms = 1200.0;
  snprintf(bts[0].status, sizeof(bts[0].status), "ok");
  snprintf(bts[1].file, sizeof(bts[1].file), "B.fst");
  bts[1].duration_ms = 5000.0;
  snprintf(bts[1].status, sizeof(bts[1].status), "timeout");

  tmt_result_list empty_rl = {0};
  memset(&meta, 0, sizeof(meta));
  meta.baseline_failed = true;
  meta.incomplete = true;
  meta.unevaluated_count = 3;
  snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "fstar");
  snprintf(meta.baseline_error, sizeof(meta.baseline_error), "baseline verification timed out");
  meta.baseline_timings = bts;
  meta.baseline_timing_count = 2;

  tmp = tmpfile();
  assert(tmp != NULL);
  tmt_report_emit_ex(cfg, &empty_rl, &meta, tmp);
  rewind(tmp);
  nread = fread(buf, 1, sizeof(buf) - 1, tmp);
  buf[nread] = '\0';
  fclose(tmp);
  assert(strstr(buf, "\"evaluation\": \"baseline-failed\"") != NULL);
  assert(strstr(buf, "\"baselineStage\": \"fstar\"") != NULL);
  assert(strstr(buf, "\"baselineTimings\"") != NULL);
  assert(strstr(buf, "\"status\": \"timeout\"") != NULL);
  assert(strstr(buf, "\"graceExited\": 0, \"graceEscalated\": 0") != NULL);

  /* 4. PICT v060-dogfood matrix (23 rows) */
  if (tsv_path && tmt_file_exists(tsv_path)) {
    FILE *fp = fopen(tsv_path, "r");
    assert(fp != NULL);
    char line[256];
    assert(fgets(line, sizeof(line), fp) != NULL);
    int rows = 0;
    while (fgets(line, sizeof(line), fp)) {
      char gr[32], bo[32], of[32], ah[32], ui[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s", gr, bo, of, ah, ui) != 5) continue;

      /* Check unused ignore axis */
      const char *snip =
        (strcmp(ui, "UnusedUnscoped") == 0)  ? "let f (x:int) : int = x // tmt:ignore\n" :
        (strcmp(ui, "UnusedQualified") == 0) ? "let f (x:int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary@99]\n" :
                                               "let f (x:int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n";
      TmtPulseTypes_candidate pc[16];
      uint32_t pnc = TmtPulseExtractor_extract_fst((uint8_t *)snip, (uint32_t)strlen(snip), pc, 16, false, false);
      tmt_file_index pidx;
      assert(tmt_file_index_build(&pidx, snip, strlen(snip)));
      size_t uw = tmt_warn_unused_ignore_directives(&pidx, "p.fst", pc, pnc, snip, strlen(snip), NULL);
      if (strcmp(ui, "UnusedUnscoped") == 0 || strcmp(ui, "UnusedQualified") == 0) {
        assert(uw == 1);
      } else {
        assert(uw == 0);
      }
      tmt_file_index_free(&pidx);

      /* Check JSON summary grace counters and evaluation state */
      item.grace_exited = (strcmp(gr, "GraceExited") == 0);
      item.grace_escalated = (strcmp(gr, "GraceEscalated") == 0);
      item.verdict = (item.grace_exited || item.grace_escalated) ? 7 : 1;
      memset(&meta, 0, sizeof(meta));
      if (strcmp(bo, "Ok") != 0) {
        meta.baseline_failed = true;
        meta.incomplete = true;
        snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "%s",
                 (strncmp(bo, "FStar", 5) == 0) ? "fstar" : "test-cmd");
        snprintf(meta.baseline_error, sizeof(meta.baseline_error), "failed");
      }
      /* Check report emission across requested OutputFormat */
      cfg->format =
        (strcmp(of, "Text") == 0)  ? TMT_FMT_TEXT :
        (strcmp(of, "Jsonl") == 0) ? TMT_FMT_JSONL :
        (strcmp(of, "Sarif") == 0) ? TMT_FMT_SARIF : TMT_FMT_JSON;
      FILE *tf = tmpfile();
      assert(tf != NULL);
      tmt_report_emit_ex(cfg, meta.baseline_failed ? &empty_rl : &rl, &meta, tf);
      rewind(tf);
      size_t nr = fread(buf, 1, sizeof(buf) - 1, tf);
      buf[nr] = '\0';
      fclose(tf);
      if (cfg->format == TMT_FMT_JSON) {
        if (meta.baseline_failed) {
          assert(strstr(buf, "\"evaluation\": \"baseline-failed\"") != NULL);
        } else {
          assert(strstr(buf, "\"evaluation\": \"complete\"") != NULL);
          if (strcmp(gr, "GraceExited") == 0) {
            assert(strstr(buf, "\"graceExited\": 1, \"graceEscalated\": 0") != NULL);
          } else if (strcmp(gr, "GraceEscalated") == 0) {
            assert(strstr(buf, "\"graceExited\": 0, \"graceEscalated\": 1") != NULL);
          } else {
            assert(strstr(buf, "\"graceExited\": 0, \"graceEscalated\": 0") != NULL);
          }
        }
      } else if (cfg->format == TMT_FMT_TEXT) {
        if (meta.baseline_failed) {
          assert(strstr(buf, "BASELINE FAILED") != NULL);
        } else {
          assert(strstr(buf, "Summary:") != NULL);
        }
      } else if (cfg->format == TMT_FMT_SARIF) {
        assert(strstr(buf, "\"version\": \"2.1.0\"") != NULL);
      }
      rows++;
    }
    fclose(fp);
    assert(rows >= 23);
    printf("PASS: PICT v060-dogfood (%d rows + graceExited/graceEscalated + baseline-failed JSON + unused ignore)\n", rows);
  } else {
    puts("PASS: v0.6.0 dogfood fixes");
  }
  free(cfg);
}

static void test_v070_dogfood_fixes(const char *pict_path) {
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);

  /* 1. CLI parsing for --no-config, --audit-ignores, --after-failed-trial */
  tmt_config_init(cfg);
  char err[256] = "";
  char *argv1[] = {
    "targeted-mutation-fstar", "analyze",
    "--no-config", "--audit-ignores",
    "--after-failed-trial", "echo reset",
    "fixtures/ThresholdDemo.fst"
  };
  assert(tmt_config_parse_args(cfg, 7, argv1, err, sizeof(err)));
  assert(cfg->no_config);
  assert(cfg->audit_ignores);
  assert(strcmp(cfg->after_failed_trial, "echo reset") == 0);
  assert(tmt_argv_has_no_config(7, argv1));

  char *argv_val[] = { "targeted-mutation-fstar", "list", "--exclude", "--no-config", "fixtures/ThresholdDemo.fst" };
  assert(!tmt_argv_has_no_config(5, argv_val));

  /* 2. Project config loading for auditIgnores and afterFailedTrial */
  const char *tmp_cfg = "build/test_v070_cfg.json";
  const char *cfg_json = "{\"auditIgnores\": true, \"afterFailedTrial\": \"sh reset.sh\"}\n";
  assert(tmt_write_file(tmp_cfg, cfg_json, strlen(cfg_json)));
  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, tmp_cfg);
  assert(cfg->audit_ignores);
  assert(strcmp(cfg->after_failed_trial, "sh reset.sh") == 0);
  remove(tmp_cfg);

  /* 3. Checkpoint round-trip for ignoredKillable */
  tmt_trial_result item;
  memset(&item, 0, sizeof(item));
  snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-v070-ignkill");
  snprintf(item.mutant.file, sizeof(item.mutant.file), "fixtures/ThresholdDemo.fst");
  item.mutant.cand.rule_id = 1;
  item.mutant.cand.edit.line = 10;
  item.mutant.cand.edit.col = 5;
  snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), "gte");
  snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), "gt");
  item.verdict = 8;
  item.proof_passed = false;
  item.ignored_killable = true;
  snprintf(item.detail, sizeof(item.detail), "tmt:ignore hides killable mutation (killed by F* proof)");

  const char *tmp_cp = "build/test_v070_cp.jsonl";
  remove(tmp_cp);
  assert(tmt_checkpoint_append_ex(tmp_cp, "ctx070", "pctx070", &item, NULL));
  tmt_result_list loaded = {0};
  size_t mis = 0;
  assert(tmt_checkpoint_load_ex(tmp_cp, "ctx070", "pctx070", false, &loaded, &mis, NULL, NULL));
  assert(loaded.count == 1);
  assert(loaded.items[0].ignored_killable == true);
  assert(loaded.items[0].verdict == 8);
  assert(strstr(loaded.items[0].detail, "killed by F* proof") != NULL);
  free(loaded.items);
  remove(tmp_cp);

  /* 4. PICT v070-dogfood matrix */
  FILE *fp = fopen(pict_path, "r");
  if (fp) {
    char line[512];
    int rows = 0;
    if (fgets(line, sizeof(line), fp) == NULL) { fclose(fp); free(cfg); assert(0); }
    tmt_result_list rl = { &item, 1, 1 };
    char buf[4096];
    while (fgets(line, sizeof(line), fp)) {
      char ai[32], af[32], ts[32], cm[32], of[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s", ai, af, ts, cm, of) != 5) continue;

      tmt_report_meta meta;
      memset(&meta, 0, sizeof(meta));
      meta.audit_ignores = (strcmp(ai, "Off") != 0);
      item.ignored_killable = (strcmp(ai, "OnKilledByProof") == 0 || strcmp(ai, "OnKilledByTest") == 0);
      if (strcmp(ts, "None") == 0) {
        item.verdict = 8;
        snprintf(item.detail, sizeof(item.detail),
                 strcmp(ai, "OnKilledByTest") == 0
                   ? "tmt:ignore hides killable mutation (killed by Layer 2 test)"
                   : "tmt:ignore hides killable mutation (killed by F* proof)");
      } else {
        item.verdict = 7;
        item.ignored_killable = false;
        snprintf(item.detail, sizeof(item.detail),
                 strcmp(ts, "Layer2TestCmd") == 0
                   ? "Layer 2 --test-cmd timed out after 4s (setup 0.1s, exec 4.0s)"
                   : "F* verification timed out after 2s (stage 1: --admit_except)");
      }

      cfg->format =
        (strcmp(of, "Text") == 0)  ? TMT_FMT_TEXT :
        (strcmp(of, "Jsonl") == 0) ? TMT_FMT_JSONL :
        (strcmp(of, "Sarif") == 0) ? TMT_FMT_SARIF : TMT_FMT_JSON;
      FILE *tf = tmpfile();
      assert(tf != NULL);
      tmt_report_emit_ex(cfg, &rl, &meta, tf);
      rewind(tf);
      size_t nr = fread(buf, 1, sizeof(buf) - 1, tf);
      buf[nr] = '\0';
      fclose(tf);

      if (cfg->format == TMT_FMT_JSON) {
        if (meta.audit_ignores) {
          assert(strstr(buf, "\"ignoredKillable\":") != NULL);
        }
        if (item.ignored_killable) {
          assert(strstr(buf, "\"ignoredKillable\":true") != NULL);
          assert(strstr(buf, "\"ignoredKillable\": 1") != NULL);
        }
      } else if (cfg->format == TMT_FMT_TEXT) {
        if (item.ignored_killable) {
          assert(strstr(buf, "IGNORED (KILL)") != NULL);
          assert(strstr(buf, "1 ignored_killable") != NULL);
        } else {
          assert(strstr(buf, "Summary:") != NULL);
        }
      } else if (cfg->format == TMT_FMT_JSONL) {
        assert(strstr(buf, "\"id\":\"tmt-v070-ignkill\"") != NULL);
        if (item.ignored_killable) {
          assert(strstr(buf, "\"ignoredKillable\":true") != NULL);
        }
      } else if (cfg->format == TMT_FMT_SARIF) {
        assert(strstr(buf, "\"version\": \"2.1.0\"") != NULL);
      }
      if (strcmp(cm, "NoConfigFlag") == 0) {
        char *av[] = { "targeted-mutation-fstar", "analyze", "--no-config", "a.fst" };
        assert(tmt_argv_has_no_config(4, av));
      } else {
        char *av[] = { "targeted-mutation-fstar", "analyze", "--exclude", "--no-config", "a.fst" };
        assert(!tmt_argv_has_no_config(5, av));
      }
      (void)af;
      rows++;
    }
    fclose(fp);
    assert(rows >= 25);
    printf("PASS: PICT v070-dogfood (%d rows + --audit-ignores + --after-failed-trial + --no-config + timeout detail)\n", rows);
  } else {
    puts("PASS: v0.7.0 dogfood fixes");
  }
  free(cfg);
}

static void test_v080_dogfood_fixes(const char *pict_path) {
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  char err[256] = "";

  /* 1. CLI parsing for --skip-killed-from (repeatable) and --no-config value disambiguation */
  tmt_config_init(cfg);
  char *argv_sk[] = {
    "targeted-mutation-fstar", "analyze",
    "--skip-killed-from", "unit.json",
    "--skip-killed-from", "int.json",
    "fixtures/ThresholdDemo.fst"
  };
  assert(tmt_config_parse_args(cfg, 7, argv_sk, err, sizeof(err)));
  assert(cfg->skip_killed_from_count == 2);
  assert(strcmp(cfg->skip_killed_from[0], "unit.json") == 0);
  assert(strcmp(cfg->skip_killed_from[1], "int.json") == 0);

  char *argv_nc_val[] = {
    "targeted-mutation-fstar", "analyze", "--skip-killed-from", "--no-config", "a.fst"
  };
  assert(!tmt_argv_has_no_config(5, argv_nc_val));

  /* 2. Project config loading for skipKilledFrom and explicit timeout */
  const char *tmp_cfg = "build/test_v080_cfg.json";
  const char *cfg_json = "{\"skipKilledFrom\": [\"a.json\", \"b.json\"], \"timeout\": 12}\n";
  assert(tmt_write_file(tmp_cfg, cfg_json, strlen(cfg_json)));
  tmt_config_init(cfg);
  assert(!cfg->timeout_explicit);
  tmt_config_load_project_file(cfg, tmp_cfg);
  assert(cfg->skip_killed_from_count == 2);
  assert(strcmp(cfg->skip_killed_from[0], "a.json") == 0);
  assert(strcmp(cfg->skip_killed_from[1], "b.json") == 0);
  assert(cfg->timeout_sec == 12 && cfg->timeout_explicit);
  remove(tmp_cfg);

  /* 3. tmt_prior_report_load_killed filtering and error handling */
  const char *tmp_rep1 = "build/test_v080_rep1.json";
  const char *rep1_json =
    "{\n"
    "  \"schemaVersion\": 1,\n"
    "  \"evaluation\": \"complete\",\n"
    "  \"results\": [\n"
    "    {\"id\":\"tmt-pk1\",\"verdict\":\"proof_killed\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false,\"detail\":\"rejected by Z3\"},\n"
    "    {\"id\":\"tmt-tk1\",\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":true,\"detail\":\"caught by unit\"},\n"
    "    {\"id\":\"tmt-sg-notest\",\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":false,\"testFailed\":false},\n"
    "    {\"id\":\"tmt-surv\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false},\n"
    "    {\"id\":\"tmt-igap\",\"verdict\":\"input_gap\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false},\n"
    "    {\"id\":\"tmt-to\",\"verdict\":\"timeout\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false},\n"
    "    {\"id\":\"tmt-ign\",\"verdict\":\"ignored\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false},\n"
    "    {\"id\":\"tmt-infra\",\"verdict\":\"proof_killed\",\"infraError\":true}\n"
    "  ]\n"
    "}\n";
  assert(tmt_write_file(tmp_rep1, rep1_json, strlen(rep1_json)));

  tmt_result_index pk_list = {0};
  assert(tmt_prior_report_load_killed(tmp_rep1, &pk_list, err, sizeof(err)));
  assert(pk_list.rows.count == 2);
  assert(strcmp(pk_list.rows.items[0].mutant.finding_id, "tmt-pk1") == 0);
  assert(pk_list.rows.items[0].verdict == 1 && pk_list.rows.items[0].skipped_from_prior);
  assert(strcmp(pk_list.rows.items[1].mutant.finding_id, "tmt-tk1") == 0);
  assert(pk_list.rows.items[1].verdict == 2 && pk_list.rows.items[1].test_ran && pk_list.rows.items[1].test_failed && pk_list.rows.items[1].skipped_from_prior);

  /* Loading a second report upgrading tmt-tk1 to proof_killed prefers proof_killed */
  const char *tmp_rep2 = "build/test_v080_rep2.json";
  const char *rep2_json = "{\"results\":[{\"id\":\"tmt-tk1\",\"verdict\":\"proof_killed\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false}]}\n";
  assert(tmt_write_file(tmp_rep2, rep2_json, strlen(rep2_json)));
  assert(tmt_prior_report_load_killed(tmp_rep2, &pk_list, err, sizeof(err)));
  assert(pk_list.rows.count == 2);
  assert(pk_list.rows.items[1].verdict == 1);
  free(pk_list.heads); free(pk_list.rows.items);
  remove(tmp_rep1);
  remove(tmp_rep2);

  /* Missing or invalid prior report fails explicitly without mutating out_killed */
  tmt_result_index bad_list = {0};
  assert(!tmt_prior_report_load_killed("build/does_not_exist_v080.json", &bad_list, err, sizeof(err)));
  assert(strstr(err, "cannot read") != NULL);
  const char *tmp_bad = "build/test_v080_bad.json";
  const char *bad_payloads[] = {
    "{\"schemaVersion\":1}\n",
    "{\"results\":[}",
    "{\"results\":[{\"id\":\"tmt-x\",\"verdict\":\"proof_killed\"",
    "{\"results\":[]} trailing",
    "{\"results\":[{\"id\":123,\"verdict\":\"proof_killed\"}]}",
    "{\"results\":[{\"id\":\"tmt-\\u0000x\",\"verdict\":\"proof_killed\"}]}",
    "{\"results\":[{\"id\":\"tmt-\\ud800x\",\"verdict\":\"proof_killed\"}]}"
  };
  for (size_t bi = 0; bi < sizeof(bad_payloads) / sizeof(bad_payloads[0]); bi++) {
    assert(tmt_write_file(tmp_bad, bad_payloads[bi], strlen(bad_payloads[bi])));
    assert(!tmt_prior_report_load_killed(tmp_bad, &bad_list, err, sizeof(err)));
    assert(bad_list.rows.count == 0);
  }
  /* Non-ASCII \u00e9 in verdict must decode to UTF-8 and NOT match "proof_killed" */
  const char *uni_payload = "{\"results\":[{\"id\":\"tmt-uni\",\"verdict\":\"proof_\\u00e9killed\",\"fileHash\":\"0123456789abcdef\"}]}\n";
  assert(tmt_write_file(tmp_bad, uni_payload, strlen(uni_payload)));
  assert(tmt_prior_report_load_killed(tmp_bad, &bad_list, err, sizeof(err)));
  assert(bad_list.rows.count == 0);
  const char nul_payload[] = "{\"results\":[]}\0extra";
  assert(tmt_write_file(tmp_bad, nul_payload, sizeof(nul_payload) - 1));
  assert(!tmt_prior_report_load_killed(tmp_bad, &bad_list, err, sizeof(err)));
  assert(bad_list.rows.count == 0);
  remove(tmp_bad);
  free(bad_list.heads); free(bad_list.rows.items);

  /* 4. PICT v080-dogfood matrix */
  FILE *fp = fopen(pict_path, "r");
  assert(fp != NULL);
  {
    char line[512];
    int rows = 0;
    if (fgets(line, sizeof(line), fp) == NULL) { fclose(fp); free(cfg); assert(0); }
    tmt_trial_result item;
    memset(&item, 0, sizeof(item));
    snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-v080-prior");
    snprintf(item.mutant.file, sizeof(item.mutant.file), "fixtures/ThresholdDemo.fst");
    item.mutant.cand.rule_id = 1;
    item.mutant.cand.edit.line = 10;
    item.mutant.cand.edit.col = 5;
    snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), "gte");
    snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), "gt");
    tmt_result_list rl = { &item, 1, 1 };
    char buf[4096];

    while (fgets(line, sizeof(line), fp)) {
      char pr[32], ts[32], ip[32], cm[32], of[32];
      if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s", pr, ts, ip, cm, of) != 5) continue;

      /* Exercise TimeoutSource factor */
      tmt_config_init(cfg);
      if (strcmp(ts, "CliExplicit") == 0) {
        char *av_to[] = { "targeted-mutation-fstar", "analyze", "--timeout", "7", "a.fst" };
        assert(tmt_config_parse_args(cfg, 5, av_to, err, sizeof(err)));
        assert(cfg->timeout_explicit && cfg->timeout_sec == 7);
      } else if (strcmp(ts, "ConfigExplicit") == 0) {
        const char *tc = "build/test_v080_pict_cfg.json";
        assert(tmt_write_file(tc, "{\"timeout\": 9}\n", 15));
        tmt_config_load_project_file(cfg, tc);
        remove(tc);
        assert(cfg->timeout_explicit && cfg->timeout_sec == 9);
      } else {
        assert(!cfg->timeout_explicit);
      }

      /* Exercise InvalidFile factor */
      if (strcmp(pr, "InvalidFile") == 0) {
        tmt_result_index inv = {0};
        assert(!tmt_prior_report_load_killed("build/nonexistent_pict_v080.json", &inv, err, sizeof(err)));
        free(inv.heads); free(inv.rows.items);
        rows++;
        continue;
      }

      tmt_report_meta meta;
      memset(&meta, 0, sizeof(meta));
      item.skipped_from_prior = false;
      item.unevaluated = false;
      item.test_ran = false;
      item.test_failed = false;
      item.proof_passed = false;

      if (strcmp(pr, "ProofKilled") == 0) {
        meta.has_prior_reports = true;
        item.verdict = 1;
        item.skipped_from_prior = true;
      } else if (strcmp(pr, "TestKilledSpecGap") == 0) {
        meta.has_prior_reports = true;
        item.verdict = 2;
        item.proof_passed = true;
        item.test_ran = true;
        item.test_failed = true;
        item.skipped_from_prior = true;
      } else if (strcmp(pr, "ProofOnlySpecGap") == 0) {
        meta.has_prior_reports = true;
        item.verdict = 2;
        item.proof_passed = true;
      } else {
        item.verdict = 5;
        item.proof_passed = true;
      }
      if (strcmp(ip, "DuringBaseline") == 0 || strcmp(ip, "DuringLayer2Trial") == 0) {
        meta.incomplete = true;
        meta.unevaluated_count = 1;
        item.unevaluated = true;
        item.skipped_from_prior = false;
      } else if (strcmp(ip, "AfterFirstCompleted") == 0) {
        meta.incomplete = true;
        meta.unevaluated_count = 1;
      }

      /* Exercise CheckpointMode factor */
      if (strcmp(cm, "PerTrialResume") == 0 && !item.unevaluated && !item.skipped_from_prior) {
        const char *cp_p = "build/test_v080_pict_cp.jsonl";
        remove(cp_p);
        assert(tmt_checkpoint_append_ex(cp_p, "ctx080", "pctx080", &item, NULL));
        tmt_result_list cp_ld = {0};
        size_t cp_mis = 0;
        assert(tmt_checkpoint_load_ex(cp_p, "ctx080", "pctx080", false, &cp_ld, &cp_mis, NULL, NULL));
        assert(cp_ld.count == 1 && cp_ld.items[0].verdict == item.verdict);
        free(cp_ld.items);
        remove(cp_p);
      }

      cfg->format =
        (strcmp(of, "Text") == 0)  ? TMT_FMT_TEXT :
        (strcmp(of, "Jsonl") == 0) ? TMT_FMT_JSONL :
        (strcmp(of, "Sarif") == 0) ? TMT_FMT_SARIF : TMT_FMT_JSON;
      FILE *tf = tmpfile();
      assert(tf != NULL);
      tmt_report_emit_ex(cfg, &rl, &meta, tf);
      rewind(tf);
      size_t nr = fread(buf, 1, sizeof(buf) - 1, tf);
      buf[nr] = '\0';
      fclose(tf);

      if (cfg->format == TMT_FMT_JSON) {
        if (meta.incomplete) {
          assert(strstr(buf, "\"evaluation\": \"incomplete\"") != NULL);
          assert(strstr(buf, "\"incomplete\": true") != NULL);
        }
        if (meta.has_prior_reports) {
          assert(strstr(buf, "\"skippedFromPriorReport\":") != NULL);
        }
        if (item.skipped_from_prior) {
          assert(strstr(buf, "\"evidence\":\"prior-report\"") != NULL);
          assert(strstr(buf, "\"skippedFromPriorReport\": 1") != NULL);
        }
      } else if (cfg->format == TMT_FMT_TEXT) {
        assert(strstr(buf, "Summary:") != NULL);
        if (item.skipped_from_prior) {
          assert(strstr(buf, "1 prior_report") != NULL);
        }
      } else if (cfg->format == TMT_FMT_JSONL) {
        if (!item.unevaluated) {
          assert(strstr(buf, "\"id\":\"tmt-v080-prior\"") != NULL);
          if (item.skipped_from_prior) {
            assert(strstr(buf, "\"evidence\":\"prior-report\"") != NULL);
          }
        }
      } else if (cfg->format == TMT_FMT_SARIF) {
        assert(strstr(buf, "\"version\": \"2.1.0\"") != NULL);
      }
      rows++;
    }
    fclose(fp);
    assert(rows >= 28);
    printf("PASS: PICT v080-dogfood (%d rows + --skip-killed-from + explicit timeout + SIGTERM/prior report)\n", rows);
  }
  free(cfg);
}

static void test_v090_dogfood_fixes(const char *pict_tsv) {
  /* 1. CLI & config parsing for --clean-created / cleanCreated */
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  tmt_config_init(cfg);
  assert(!cfg->clean_created);
  char *argv_cc[] = {"targeted-mutation-fstar", "analyze", "--clean-created", "fixtures/ThresholdDemo.fst"};
  char err[256] = "";
  assert(tmt_config_parse_args(cfg, 4, argv_cc, err, sizeof(err)));
  assert(cfg->clean_created);

  const char *cfg_path = "build/test_v090_cfg.json";
  assert(tmt_write_file(cfg_path, "{\"cleanCreated\": true}\n", 23));
  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, cfg_path);
  assert(cfg->clean_created);
  remove(cfg_path);

  /* 2. PICT-driven working-tree drift detection & --clean-created matrix (22 rows) */
  FILE *fp = fopen(pict_tsv, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */
  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char mt[64] = "", cc[32] = "", em[32] = "", qm[16] = "";
    if (sscanf(line, "%63s\t%31s\t%31s\t%15s", mt, cc, em, qm) != 4) continue;

    char root[256];
    snprintf(root, sizeof(root), "build/test_v090_wt_%d", rows);
    tmt_rm_rf(root);
    assert(tmt_mkdir_p(root));

    char orig_file[320];
    snprintf(orig_file, sizeof(orig_file), "%s/existing.txt", root);
    assert(tmt_write_file(orig_file, "hello\n", 6));

    tmt_config_init(cfg);
    snprintf(cfg->work_root, sizeof(cfg->work_root), "%s", root);
    snprintf(cfg->checkpoint_path, sizeof(cfg->checkpoint_path), "%s/.tmt-cp.jsonl", root);
    snprintf(cfg->baseline_out, sizeof(cfg->baseline_out), "%s/tmt-base.json", root);
    bool clean = (strcmp(cc, "CliFlag") == 0 || strcmp(cc, "ConfigKey") == 0);
    bool quiet = (strcmp(qm, "On") == 0);
    cfg->clean_created = clean;
    cfg->quiet = quiet;

    tmt_wt_snapshot snap;
    tmt_wt_snapshot_capture(&snap, cfg, NULL);
    assert(snap.active && !snap.truncated);

    char created_file[320] = "";
    char nested_dir[320] = "";
    char nested_file[320] = "";
    if (strcmp(mt, "CreatedFile") == 0) {
      snprintf(created_file, sizeof(created_file), "%s/artifact.fail", root);
      assert(tmt_write_file(created_file, "fail\n", 5));
    } else if (strcmp(mt, "CreatedNestedDir") == 0) {
      snprintf(nested_dir, sizeof(nested_dir), "%s/testdata/rapid", root);
      assert(tmt_mkdir_p(nested_dir));
      snprintf(nested_file, sizeof(nested_file), "%s/case.fail", nested_dir);
      assert(tmt_write_file(nested_file, "rapid\n", 6));
    } else if (strcmp(mt, "ModifiedFile") == 0) {
      assert(tmt_write_file(orig_file, "hello-modified-content\n", 23));
    } else if (strcmp(mt, "CreatedAndModified") == 0) {
      snprintf(created_file, sizeof(created_file), "%s/extra.fail", root);
      assert(tmt_write_file(created_file, "extra\n", 6));
      assert(tmt_write_file(orig_file, "hello-modified-content\n", 23));
    } else if (strcmp(mt, "ToolOwnOutput") == 0) {
      assert(tmt_write_file(cfg->checkpoint_path, "{\"id\":\"x\"}\n", 11));
      assert(tmt_write_file(cfg->baseline_out, "{\"findings\":[]}\n", 16));
    }

    tmt_wt_diff_report diff;
    tmt_wt_snapshot_reconcile(&snap, clean, &diff);

    FILE *ef = tmpfile();
    assert(ef != NULL);
    tmt_wt_emit_diagnostics(&diff, clean, quiet, ef);
    rewind(ef);
    char ebuf[1024];
    size_t en = fread(ebuf, 1, sizeof(ebuf) - 1, ef);
    ebuf[en] = '\0';
    fclose(ef);

    if (strcmp(mt, "None") == 0 || strcmp(mt, "ToolOwnOutput") == 0) {
      assert(diff.created_count == 0 && diff.modified_count == 0 && diff.cleaned_files == 0);
      assert(ebuf[0] == '\0');
      if (strcmp(mt, "ToolOwnOutput") == 0) {
        assert(tmt_file_exists(cfg->checkpoint_path));
        assert(tmt_file_exists(cfg->baseline_out));
      }
    } else if (strcmp(mt, "CreatedFile") == 0) {
      assert(diff.created_count == 1 && diff.modified_count == 0);
      if (clean) {
        assert(diff.cleaned_files == 1 && diff.remaining_created == 0);
        assert(!tmt_file_exists(created_file));
        if (!quiet) assert(strstr(ebuf, "cleaned 1 newly created") != NULL);
      } else {
        assert(diff.cleaned_files == 0 && diff.remaining_created == 1);
        assert(tmt_file_exists(created_file));
        assert(strstr(ebuf, "warning: tests (or another process) created 1 working-tree file(s)") != NULL);
        assert(strstr(ebuf, "--clean-created") != NULL);
      }
    } else if (strcmp(mt, "CreatedNestedDir") == 0) {
      assert(diff.created_count == 1 && diff.modified_count == 0);
      if (clean) {
        assert(diff.cleaned_files == 1 && diff.cleaned_dirs == 2 && diff.remaining_created == 0);
        assert(!tmt_file_exists(nested_file));
        assert(!tmt_dir_exists(nested_dir));
      } else {
        assert(diff.remaining_created == 1);
        assert(tmt_file_exists(nested_file));
      }
    } else if (strcmp(mt, "ModifiedFile") == 0) {
      assert(diff.created_count == 0 && diff.modified_count == 1 && diff.cleaned_files == 0);
      assert(tmt_file_exists(orig_file)); /* Never delete modified existing files */
      assert(strstr(ebuf, "modified 1 working-tree file(s)") != NULL);
    } else if (strcmp(mt, "CreatedAndModified") == 0) {
      assert(diff.created_count == 1 && diff.modified_count == 1);
      assert(tmt_file_exists(orig_file));
      if (clean) {
        assert(diff.cleaned_files == 1 && diff.remaining_created == 0);
        assert(!tmt_file_exists(created_file));
        assert(strstr(ebuf, "modified 1 working-tree file(s)") != NULL);
      } else {
        assert(diff.remaining_created == 1);
        assert(tmt_file_exists(created_file));
        assert(strstr(ebuf, "created or modified 2 working-tree file(s)") != NULL);
      }
    }

    /* Verify JSON report meta emission for workingTreeChanged / workingTreeCleaned */
    tmt_report_meta meta;
    memset(&meta, 0, sizeof(meta));
    meta.wt_changed_count = diff.remaining_created + diff.modified_count;
    meta.wt_cleaned_count = diff.cleaned_files;
    meta.wt_changed_file_count = diff.sample_count;
    for (size_t si = 0; si < diff.sample_count; si++) {
      snprintf(meta.wt_changed_files[si], TMT_MAX_PATH, "%s", diff.sample_paths[si]);
    }
    if (strcmp(em, "SigtermInterrupt") == 0) {
      meta.incomplete = true;
      meta.unevaluated_count = 1;
    } else if (strcmp(em, "BaselineFailed") == 0) {
      meta.baseline_failed = true;
      snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "test-cmd");
      snprintf(meta.baseline_error, sizeof(meta.baseline_error), "baseline failed");
    }
    cfg->format = TMT_FMT_JSON;
    tmt_result_list empty_rl = {0};
    FILE *jf = tmpfile();
    assert(jf != NULL);
    tmt_report_emit_ex(cfg, &empty_rl, &meta, jf);
    rewind(jf);
    char jbuf[4096];
    size_t jn = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
    jbuf[jn] = '\0';
    fclose(jf);

    if (meta.wt_cleaned_count > 0) {
      assert(strstr(jbuf, "\"workingTreeCleaned\": 1") != NULL);
    } else {
      assert(strstr(jbuf, "\"workingTreeCleaned\"") == NULL);
    }
    if (meta.wt_changed_count > 0) {
      assert(strstr(jbuf, "\"workingTreeChanged\":") != NULL);
      assert(strstr(jbuf, "\"workingTreeFiles\": [") != NULL);
    } else {
      assert(strstr(jbuf, "\"workingTreeChanged\"") == NULL);
    }

    tmt_wt_snapshot_free(&snap);
    tmt_rm_rf(root);
    rows++;
  }
  fclose(fp);
  assert(rows >= 22);

  /* 3. Security & edge-case regressions (rename protection, type replacement, unreadable dir, .. output path, scratch dir) */
  {
    const char *sec_root = "build/test_v090_sec";
    tmt_rm_rf(sec_root);
    assert(tmt_mkdir_p(sec_root));
    char orig_a[256], moved_b[256], type_f[256], scratch_sub[256], scratch_f[256];
    snprintf(orig_a, sizeof(orig_a), "%s/orig.txt", sec_root);
    snprintf(moved_b, sizeof(moved_b), "%s/moved.txt", sec_root);
    snprintf(type_f, sizeof(type_f), "%s/was_file", sec_root);
    snprintf(scratch_sub, sizeof(scratch_sub), "%s/tmt-scratch", sec_root);
    snprintf(scratch_f, sizeof(scratch_f), "%s/tmp.dat", scratch_sub);
    assert(tmt_write_file(orig_a, "keep-me\n", 8));
    assert(tmt_write_file(type_f, "file\n", 5));
    assert(tmt_mkdir_p(scratch_sub));

    tmt_config_init(cfg);
    snprintf(cfg->work_root, sizeof(cfg->work_root), "%s", sec_root);
    snprintf(cfg->checkpoint_path, sizeof(cfg->checkpoint_path), "%s/newdir/../cp.jsonl", sec_root);
    cfg->clean_created = true;

    tmt_wt_snapshot sec_snap;
    tmt_wt_snapshot_capture(&sec_snap, cfg, scratch_sub);
    assert(sec_snap.active && !sec_snap.truncated);

    /* Rename existing file -> must NOT be deleted by --clean-created */
    assert(rename(orig_a, moved_b) == 0);
    /* Create unrelated empty directory -> must NOT be deleted by --clean-created */
    char empty_d[256];
    snprintf(empty_d, sizeof(empty_d), "%s/unrelated_empty_dir", sec_root);
    assert(tmt_mkdir_p(empty_d));
    /* Replace file with directory -> must be reported as modified, NOT deleted */
    assert(remove(type_f) == 0);
    assert(tmt_mkdir_p(type_f));
    /* Create file inside scratch_dir -> must be ignored */
    assert(tmt_write_file(scratch_f, "scratch\n", 8));
    /* Create checkpoint via non-existent parent + .. -> must NOT be deleted */
    char cp_real[256];
    snprintf(cp_real, sizeof(cp_real), "%s/cp.jsonl", sec_root);
    assert(tmt_write_file(cp_real, "{\"id\":\"ok\"}\n", 12));

    tmt_wt_diff_report sdiff;
    tmt_wt_snapshot_reconcile(&sec_snap, true, &sdiff);
    assert(sdiff.cleaned_files == 0 && sdiff.cleaned_dirs == 0);
    assert(sdiff.modified_count == 2); /* moved.txt + was_file type change */
    assert(tmt_file_exists(moved_b));
    assert(tmt_dir_exists(empty_d));
    assert(tmt_dir_exists(type_f));
    assert(tmt_file_exists(cp_real));
    assert(tmt_file_exists(scratch_f));
    tmt_wt_snapshot_free(&sec_snap);
    tmt_rm_rf(sec_root);

#ifndef _WIN32
    /* Unreadable directory at start -> marks snapshot incomplete and disables --clean-created */
    const char *perm_root = "build/test_v090_perm";
    tmt_rm_rf(perm_root);
    char locked_dir[256], locked_file[256], extra_f[256];
    snprintf(locked_dir, sizeof(locked_dir), "%s/locked", perm_root);
    snprintf(locked_file, sizeof(locked_file), "%s/secret.txt", locked_dir);
    snprintf(extra_f, sizeof(extra_f), "%s/new.fail", perm_root);
    assert(tmt_mkdir_p(locked_dir));
    assert(tmt_write_file(locked_file, "keep\n", 5));
    assert(chmod(locked_dir, 0000) == 0);

    tmt_config_init(cfg);
    snprintf(cfg->work_root, sizeof(cfg->work_root), "%s", perm_root);
    tmt_wt_snapshot psnap;
    tmt_wt_snapshot_capture(&psnap, cfg, NULL);
    assert(psnap.active && psnap.truncated);

    assert(chmod(locked_dir, 0755) == 0);
    assert(tmt_write_file(extra_f, "fail\n", 5));
    tmt_wt_diff_report pdiff;
    tmt_wt_snapshot_reconcile(&psnap, true, &pdiff);
    assert(pdiff.snapshot_truncated);
    assert(pdiff.cleaned_files == 0);
    assert(tmt_file_exists(locked_file));
    assert(tmt_file_exists(extra_f));
    tmt_wt_snapshot_free(&psnap);
    tmt_rm_rf(perm_root);
#endif
  }

  free(cfg);
  printf("PASS: PICT v090-dogfood (%d rows + working-tree drift detection + --clean-created + security regressions)\n", rows);
}

static void test_v100_dogfood_fixes(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  int rows = 0;

  while (fgets(line, sizeof(line), fp)) {
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '\n' || *p == '\r') continue;
    char *nl = strpbrk(p, "\r\n");
    if (nl) *nl = '\0';

    char *cols[4] = {0};
    int nc = 0;
    char *tok = p;
    while (nc < 4 && tok) {
      cols[nc++] = tok;
      char *tab = strchr(tok, '\t');
      if (tab) { *tab = '\0'; tok = tab + 1; }
      else tok = NULL;
    }
    assert(nc == 4);
    const char *feat = cols[0];
    const char *fmt_s = cols[1];
    const char *state_s = cols[2];
    const char *input_s = cols[3];
    rows++;

    if (strcmp(feat, "UnusedIgnoreHint") == 0) {
      const char *src =
        "module HintDemo\n"
        "let f (x: int) : bool =\n"
        "  x >= 10 // tmt:ignore[boolean-op-swap] wrong rule\n"
        "let g (x: int) : int = x // tmt:ignore no candidates here\n";
      TmtPulseTypes_candidate cands[64];
      uint32_t cnt = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src),
                                                   cands, 64, false, false);
      tmt_file_index idx;
      assert(tmt_file_index_build(&idx, src, strlen(src)));
      const char *tmp = "build/test_v100_unused.txt";
      FILE *ef = fopen(tmp, "wb");
      assert(ef != NULL);
      size_t w = tmt_warn_unused_ignore_directives(&idx, "HintDemo.fst", cands, cnt, src, strlen(src), ef);
      fclose(ef);
      size_t elen = 0;
      char *ebuf = tmt_read_file(tmp, &elen);
      assert(ebuf != NULL);
      if (strcmp(state_s, "Normal") == 0) {
        assert(w == 2);
        assert(strstr(ebuf, "available on line 3:") != NULL);
        assert(strstr(ebuf, "infix-cmp-boundary@5:>") != NULL);
      } else {
        assert(strstr(ebuf, "HintDemo.fst:4: unused tmt:ignore directive (matched 0 mutation candidates)\n") != NULL);
      }
      free(ebuf);
      remove(tmp);
      tmt_file_index_free(&idx);
    } else if (strcmp(feat, "OptionTypo") == 0) {
      tmt_config_init(cfg);
      char err[256] = "";
      if (strcmp(state_s, "Normal") == 0) {
        char *argv[] = {"tmfstar", "--fail-on-gap", "a.fst"};
        assert(!tmt_config_parse_args(cfg, 3, argv, err, sizeof(err)));
        assert(strstr(err, "Did you mean '--fail-on-gaps'?") != NULL);
      } else {
        char *argv[] = {"tmfstar", "--format"};
        assert(!tmt_config_parse_args(cfg, 2, argv, err, sizeof(err)));
        assert(strstr(err, "requires a value") != NULL);
      }
    } else if (strcmp(feat, "MarkdownReport") == 0) {
      tmt_config_init(cfg);
      cfg->format = TMT_FMT_MARKDOWN;
      cfg->verbose = (strcmp(state_s, "VerboseSuppressed") == 0);
      tmt_trial_result items[2];
      memset(items, 0, sizeof(items));
      snprintf(items[0].mutant.finding_id, sizeof(items[0].mutant.finding_id), "tmt-1111111111111111");
      snprintf(items[0].mutant.file, sizeof(items[0].mutant.file), "A.fst");
      items[0].mutant.cand.edit.line = 10;
      items[0].mutant.cand.edit.col = 7;
      items[0].mutant.cand.rule_id = 1;
      snprintf(items[0].mutant.original_text, sizeof(items[0].mutant.original_text), "gte");
      snprintf(items[0].mutant.replacement_text, sizeof(items[0].mutant.replacement_text), "gt");
      items[0].verdict = 2; /* spec_gap */
      items[0].proof_passed = true;
      if (strcmp(state_s, "VerboseSuppressed") == 0) {
        items[0].suppressed_by_baseline = true;
      }

      snprintf(items[1].mutant.finding_id, sizeof(items[1].mutant.finding_id), "tmt-2222222222222222");
      snprintf(items[1].mutant.file, sizeof(items[1].mutant.file), "B.fst");
      items[1].mutant.cand.edit.line = 20;
      items[1].mutant.cand.edit.col = 4;
      items[1].mutant.cand.rule_id = 2;
      snprintf(items[1].mutant.original_text, sizeof(items[1].mutant.original_text), ">=");
      snprintf(items[1].mutant.replacement_text, sizeof(items[1].mutant.replacement_text), ">");
      items[1].verdict = 1; /* proof_killed */
      if (strcmp(state_s, "Incomplete") == 0) {
        items[1].unevaluated = true;
      }

      tmt_result_list rl = { items, 2, 2 };
      tmt_report_meta meta;
      memset(&meta, 0, sizeof(meta));
      tmt_baseline_timing bt;
      memset(&bt, 0, sizeof(bt));
      if (strcmp(state_s, "BaselineFailed") == 0) {
        meta.baseline_failed = true;
        snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "fstar");
        snprintf(meta.baseline_error, sizeof(meta.baseline_error), "baseline failed");
        snprintf(bt.file, sizeof(bt.file), "A.fst");
        bt.duration_ms = 1200.0;
        snprintf(bt.status, sizeof(bt.status), "failed");
        meta.baseline_timings = &bt;
        meta.baseline_timing_count = 1;
      } else if (strcmp(state_s, "Incomplete") == 0) {
        meta.incomplete = true;
        meta.unevaluated_count = 1;
      }

      const char *tmp = "build/test_v100_md.md";
      FILE *mf = fopen(tmp, "wb");
      assert(mf != NULL);
      tmt_report_emit_ex(cfg, &rl, &meta, mf);
      fclose(mf);
      size_t mlen = 0;
      char *mbuf = tmt_read_file(tmp, &mlen);
      assert(mbuf != NULL);
      if (strcmp(state_s, "BaselineFailed") == 0) {
        assert(strstr(mbuf, "Baseline Failed") != NULL);
        assert(strstr(mbuf, "| `A.fst` | 1.2s | failed |") != NULL);
      } else if (strcmp(state_s, "Incomplete") == 0) {
        assert(strstr(mbuf, "Incomplete run:") != NULL);
        assert(strstr(mbuf, "| Unevaluated | 1 |") != NULL);
      } else if (strcmp(state_s, "VerboseSuppressed") == 0) {
        assert(strstr(mbuf, "**SUPPRESSED**") != NULL);
        assert(strstr(mbuf, "| Suppressed (baseline) | 1 |") != NULL);
      } else {
        assert(strstr(mbuf, "## Per-File Summary") != NULL);
        assert(strstr(mbuf, "// tmt:ignore[mach-cmp-boundary@7:gt] equivalent") != NULL);
      }
      free(mbuf);
      remove(tmp);
    } else if (strcmp(feat, "PerFileAndUnreached") == 0) {
      tmt_config_init(cfg);
      cfg->format = (strcmp(fmt_s, "Markdown") == 0) ? TMT_FMT_MARKDOWN : TMT_FMT_TEXT;
      cfg->verbose = (strcmp(state_s, "VerboseSuppressed") == 0);
      tmt_trial_result items[3];
      memset(items, 0, sizeof(items));
      for (int k = 0; k < 2; k++) {
        snprintf(items[k].mutant.finding_id, sizeof(items[k].mutant.finding_id), "tmt-unr%d", k);
        snprintf(items[k].mutant.file, sizeof(items[k].mutant.file), "Dead.fst");
        items[k].mutant.cand.edit.line = (uint32_t)(10 + k);
        items[k].mutant.cand.edit.col = 3;
        items[k].mutant.cand.rule_id = 2;
        snprintf(items[k].mutant.original_text, sizeof(items[k].mutant.original_text), ">=");
        snprintf(items[k].mutant.replacement_text, sizeof(items[k].mutant.replacement_text), ">");
        items[k].verdict = 6; /* unreached */
      }
      snprintf(items[2].mutant.finding_id, sizeof(items[2].mutant.finding_id), "tmt-live1");
      snprintf(items[2].mutant.file, sizeof(items[2].mutant.file), "Live.fst");
      items[2].mutant.cand.edit.line = 5;
      items[2].mutant.cand.edit.col = 3;
      items[2].mutant.cand.rule_id = 2;
      snprintf(items[2].mutant.original_text, sizeof(items[2].mutant.original_text), ">=");
      snprintf(items[2].mutant.replacement_text, sizeof(items[2].mutant.replacement_text), ">");
      items[2].verdict = 2;
      items[2].suppressed_by_baseline = true;

      tmt_result_list rl = { items, 3, 3 };
      const char *tmp = "build/test_v100_pf.txt";
      FILE *pf = fopen(tmp, "wb");
      assert(pf != NULL);
      tmt_report_emit_ex(cfg, &rl, NULL, pf);
      fclose(pf);
      size_t plen = 0;
      char *pbuf = tmt_read_file(tmp, &plen);
      assert(pbuf != NULL);
      if (cfg->verbose) {
        assert(strstr(pbuf, "SUPPRESSED") != NULL);
        assert(strstr(pbuf, "consider --exclude") == NULL && strstr(pbuf, "consider `--exclude`") == NULL);
      } else {
        assert(strstr(pbuf, "2 unreached edits") != NULL);
        if (cfg->format == TMT_FMT_TEXT) {
          assert(strstr(pbuf, "Per-file summary:") != NULL);
        } else {
          assert(strstr(pbuf, "## Unreached Files") != NULL);
        }
      }
      free(pbuf);
      remove(tmp);
    } else if (strcmp(feat, "ExplainQuery") == 0) {
      tmt_config_init(cfg);
      if (strcmp(fmt_s, "Json") == 0) cfg->format = TMT_FMT_JSON;
      else if (strcmp(fmt_s, "Markdown") == 0) cfg->format = TMT_FMT_MARKDOWN;
      else cfg->format = TMT_FMT_TEXT;

      const char *rep =
        "{\"schemaVersion\":1,\"results\":["
        "{\"id\":\"tmt-aaaa111122223333\",\"file\":\"fixtures/ThresholdDemo.fst\",\"line\":10,\"column\":7,"
        "\"rule\":\"mach-cmp-boundary/v1\",\"original\":\"gte\",\"replacement\":\"gt\",\"enclosingFn\":\"is_adult_weak\","
        "\"verdict\":\"input_gap\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false,\"suppressed\":false,"
        "\"durationMs\":42.5,\"witness\":18,\"synthesizedThreshold\":18,\"detail\":\"F* proof accepted mutant\"},"
        "{\"id\":\"tmt-aaaa999988887777\",\"file\":\"fixtures/ThresholdDemo.fst\",\"line\":10,\"column\":15,"
        "\"rule\":\"int-literal-threshold/v1\",\"original\":\"18ul\",\"replacement\":\"17ul\",\"enclosingFn\":\"is_adult_weak\","
        "\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":false,\"testFailed\":false,\"suppressed\":false,\"durationMs\":10.0}"
        "]}";

      const char *out_p = "build/test_v100_exp_out.txt";
      const char *err_p = "build/test_v100_exp_err.txt";
      FILE *of = fopen(out_p, "wb");
      FILE *ef = fopen(err_p, "wb");
      assert(of && ef);
      if (strcmp(state_s, "AmbiguousOrError") == 0) {
        int rc1 = tmt_explain_from_json(cfg, rep, strlen(rep), "tmt-aaaa", of, ef);
        int rc2 = tmt_explain_from_json(cfg, rep, strlen(rep), "fixtures/ThresholdDemo.fst:10", of, ef);
        int rc3 = tmt_explain_from_json(cfg, rep, strlen(rep), "tmt-nope", of, ef);
        assert(rc1 == 1 && rc2 == 1 && rc3 == 1);
      } else {
        const char *q = (strcmp(input_s, "StdinPipe") == 0) ? "fixtures/ThresholdDemo.fst:10:7" : "tmt-aaaa1111";
        int rc = tmt_explain_from_json(cfg, rep, strlen(rep), q, of, ef);
        assert(rc == 0);
      }
      fclose(of);
      fclose(ef);
      size_t olen = 0, elen = 0;
      char *obuf = tmt_read_file(out_p, &olen);
      char *ebuf = tmt_read_file(err_p, &elen);
      assert(obuf && ebuf);
      if (strcmp(state_s, "AmbiguousOrError") == 0) {
        assert(strstr(ebuf, "ambiguous ID prefix") != NULL);
        assert(strstr(ebuf, "ambiguous location") != NULL);
        assert(strstr(ebuf, "no finding matching") != NULL);
      } else {
        assert(strstr(obuf, "tmt-aaaa111122223333") != NULL);
        assert(strstr(obuf, "// tmt:ignore[mach-cmp-boundary@7:gt] equivalent") != NULL);
        assert(strstr(obuf, "18") != NULL);
      }
      free(obuf);
      free(ebuf);
      remove(out_p);
      remove(err_p);
    } else if (strcmp(feat, "ListPriorKilled") == 0) {
      /* Verify stream reader helper handles full reads and overflow cap cleanly */
      const char *tmp = "build/test_v100_stream.txt";
      assert(tmt_write_file(tmp, "{\"results\":[]}", 14));
      FILE *sf = fopen(tmp, "rb");
      assert(sf != NULL);
      size_t slen = 0;
      bool ov = false;
      char *sbuf = tmt_read_stream_all(sf, 64, &slen, &ov);
      fclose(sf);
      assert(sbuf != NULL && slen == 14 && !ov);
      free(sbuf);
      sf = fopen(tmp, "rb");
      assert(sf != NULL);
      sbuf = tmt_read_stream_all(sf, 8, &slen, &ov);
      fclose(sf);
      assert(sbuf == NULL && ov);
      remove(tmp);
    }
  }
  fclose(fp);
  assert(rows >= 21);

  /* Regression tests for Codex 6.2 Sol & 6.1 Terra review findings */
  {
    /* 1. durationMs overflow/negative and line/column 0/uint32 overflow rejected */
    tmt_config_init(cfg);
    cfg->format = TMT_FMT_JSON;
    const char *bad_dur = "{\"results\":[{\"id\":\"tmt-bad1\",\"durationMs\":1e999}]}";
    const char *neg_dur = "{\"results\":[{\"id\":\"tmt-bad1n\",\"durationMs\":-1}]}";
    const char *bad_line = "{\"results\":[{\"id\":\"tmt-bad2\",\"line\":4294967297,\"column\":1}]}";
    const char *zero_line = "{\"results\":[{\"id\":\"tmt-bad2z\",\"line\":0,\"column\":1}]}";
    const char *bad_col = "{\"results\":[{\"id\":\"tmt-bad3\",\"line\":1,\"column\":4294967297}]}";
    const char *zero_col = "{\"results\":[{\"id\":\"tmt-bad3z\",\"line\":1,\"column\":0}]}";
    const char *out_p = "build/test_v100_reg_out.txt";
    const char *err_p = "build/test_v100_reg_err.txt";
    FILE *of = fopen(out_p, "wb");
    FILE *ef = fopen(err_p, "wb");
    assert(of && ef);
    assert(tmt_explain_from_json(cfg, bad_dur, strlen(bad_dur), "tmt-bad1", of, ef) == 1);
    assert(tmt_explain_from_json(cfg, neg_dur, strlen(neg_dur), "tmt-bad1n", of, ef) == 1);
    assert(tmt_explain_from_json(cfg, bad_line, strlen(bad_line), "tmt-bad2", of, ef) == 1);
    assert(tmt_explain_from_json(cfg, zero_line, strlen(zero_line), "tmt-bad2z", of, ef) == 1);
    assert(tmt_explain_from_json(cfg, bad_col, strlen(bad_col), "tmt-bad3", of, ef) == 1);
    assert(tmt_explain_from_json(cfg, zero_col, strlen(zero_col), "tmt-bad3z", of, ef) == 1);
    /* Oversized file path (>= 1024 bytes) in JSON report must be rejected rather than truncated */
    char over_file_json[1280];
    char over_path[1040];
    memset(over_path, 'x', 1030);
    over_path[1030] = '\0';
    snprintf(over_file_json, sizeof(over_file_json),
             "{\"results\":[{\"id\":\"tmt-over\",\"file\":\"%s\",\"line\":1,\"column\":1}]}", over_path);
    assert(tmt_explain_from_json(cfg, over_file_json, strlen(over_file_json), "tmt-over", of, ef) == 1);
    fclose(of);
    fclose(ef);
    size_t olen = 0;
    char *obuf = tmt_read_file(out_p, &olen);
    assert(obuf && olen == 0);
    free(obuf);
    remove(out_p);
    remove(err_p);

    /* 2. explain does NOT disclose local files from untrusted report paths */
    const char *lfi_rep =
      "{\"results\":[{\"id\":\"tmt-lfi1\",\"file\":\"Makefile\",\"line\":1,\"column\":1,"
      "\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\","
      "\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":false,\"testFailed\":false,\"durationMs\":1.0}]}";
    of = fopen(out_p, "wb");
    ef = fopen(err_p, "wb");
    assert(of && ef);
    assert(tmt_explain_from_json(cfg, lfi_rep, strlen(lfi_rep), "tmt-lfi1", of, ef) == 0);
    fclose(of);
    fclose(ef);
    obuf = tmt_read_file(out_p, &olen);
    assert(obuf && strstr(obuf, "sourceLine") == NULL && strstr(obuf, "CC ?=") == NULL);
    free(obuf);
    remove(out_p);
    remove(err_p);

    /* 3. Long path (>255 bytes) in explain query works; >1055 bytes rejected */
    char long_q[400];
    memset(long_q, 'a', 300);
    snprintf(long_q + 300, sizeof(long_q) - 300, "/M.fst:10:5");
    tmt_config_init(cfg);
    char perr[256] = "";
    char *argv_ok[] = {"tmfstar", "explain", long_q};
    assert(tmt_config_parse_args(cfg, 3, argv_ok, perr, sizeof(perr)));
    assert(strcmp(cfg->explain_query, long_q) == 0);

    char too_long_q[1200];
    memset(too_long_q, 'b', 1100);
    too_long_q[1100] = '\0';
    tmt_config_init(cfg);
    char *argv_bad[] = {"tmfstar", "explain", too_long_q};
    assert(!tmt_config_parse_args(cfg, 3, argv_bad, perr, sizeof(perr)));
    assert(strstr(perr, "maximum length") != NULL);

    /* 4. Preceding-line unused tmt:ignore does not suggest candidates shadowed by same-line tmt:ignore */
    const char *shad_src =
      "module Shad\n"
      "// tmt:ignore[boolean-op-swap] shadowed\n"
      "let f (x: int) : bool = x >= 10 // tmt:ignore[infix-cmp-boundary] same line\n";
    TmtPulseTypes_candidate scands[32];
    uint32_t scnt = TmtPulseExtractor_extract_fst((uint8_t *)shad_src, (uint32_t)strlen(shad_src),
                                                  scands, 32, false, false);
    tmt_file_index sidx;
    assert(tmt_file_index_build(&sidx, shad_src, strlen(shad_src)));
    ef = fopen(err_p, "wb");
    assert(ef != NULL);
    size_t sw = tmt_warn_unused_ignore_directives(&sidx, "Shad.fst", scands, scnt, shad_src, strlen(shad_src), ef);
    fclose(ef);
    assert(sw == 1);
    size_t elen = 0;
    char *ebuf = tmt_read_file(err_p, &elen);
    assert(ebuf != NULL);
    assert(strstr(ebuf, "available on line 3:") == NULL);
    free(ebuf);
    remove(err_p);
    tmt_file_index_free(&sidx);

    /* 5. Mixed proof_killed + 2 unreached file is NOT aggregated into consider --exclude */
    tmt_config_init(cfg);
    cfg->format = TMT_FMT_TEXT;
    tmt_trial_result mitems[3];
    memset(mitems, 0, sizeof(mitems));
    for (int k = 0; k < 3; k++) {
      snprintf(mitems[k].mutant.finding_id, sizeof(mitems[k].mutant.finding_id), "tmt-m%d", k);
      snprintf(mitems[k].mutant.file, sizeof(mitems[k].mutant.file), "Mixed.fst");
      mitems[k].mutant.cand.edit.line = (uint32_t)(5 + k);
      mitems[k].mutant.cand.edit.col = 3;
      mitems[k].mutant.cand.rule_id = 2;
      snprintf(mitems[k].mutant.original_text, sizeof(mitems[k].mutant.original_text), ">=");
      snprintf(mitems[k].mutant.replacement_text, sizeof(mitems[k].mutant.replacement_text), ">");
      mitems[k].verdict = (k == 0) ? 1 : 6; /* 1 proof_killed, 2 unreached */
    }
    tmt_result_list mrl = { mitems, 3, 3 };
    of = fopen(out_p, "wb");
    assert(of != NULL);
    tmt_report_emit_ex(cfg, &mrl, NULL, of);
    fclose(of);
    obuf = tmt_read_file(out_p, &olen);
    assert(obuf != NULL);
    assert(strstr(obuf, "consider --exclude") == NULL);
    free(obuf);
    remove(out_p);
  }

  free(cfg);
  printf("PASS: PICT v100-dogfood (%d rows + unused ignore hints + option typo + markdown + per-file/unreached + explain + security regressions)\n", rows);
}

static void test_v110_dogfood_fixes(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  int rows = 0;

  while (fgets(line, sizeof(line), fp)) {
    char *feat = strtok(line, "\t\r\n");
    char *fmt = strtok(NULL, "\t\r\n");
    char *pc = strtok(NULL, "\t\r\n");
    char *mode = strtok(NULL, "\t\r\n");
    if (!feat || !fmt || !pc || !mode) continue;
    rows++;

    if (strcmp(feat, "SarifUriEncode") == 0) {
      char uri[256];
      if (strcmp(pc, "NormalRel") == 0) {
        assert(tmt_sarif_encode_relative_uri("src/Module.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/Module.fst") == 0);
#ifdef _WIN32
        assert(tmt_sarif_encode_relative_uri("./src\\Sub\\Mod_1.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/Sub/Mod_1.fst") == 0);
#else
        /* On POSIX, backslash is a valid filename character and must be percent-encoded as %5C */
        assert(tmt_sarif_encode_relative_uri("src/a\\b.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/a%5Cb.fst") == 0);
#endif
      } else if (strcmp(pc, "SpecialChars") == 0) {
        assert(tmt_sarif_encode_relative_uri("src/transfer #1.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/transfer%20%231.fst") == 0);
        assert(tmt_sarif_encode_relative_uri("src/a%20b?x=1.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/a%2520b%3Fx%3D1.fst") == 0);
        assert(tmt_sarif_encode_relative_uri("src/\xE3\x83\x86.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "src/%E3%83%86.fst") == 0);

        /* Verify emit_sarif emits encoded URI */
        tmt_config_init(cfg);
        cfg->format = TMT_FMT_SARIF;
        tmt_trial_result item;
        memset(&item, 0, sizeof(item));
        snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-1122334455667788");
        snprintf(item.mutant.file, sizeof(item.mutant.file), "src/transfer #1.fst");
        snprintf(item.mutant.canonical_file, sizeof(item.mutant.canonical_file), "src/transfer #1.fst");
        item.mutant.cand.edit.line = 4;
        item.mutant.cand.edit.col = 5;
        item.mutant.cand.rule_id = 2;
        snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
        snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
        item.verdict = 2;
        tmt_result_list rl = { &item, 1, 1 };
        const char *out_p = "build/test_v110_sarif.json";
        FILE *of = fopen(out_p, "wb");
        assert(of != NULL);
        tmt_report_emit_ex(cfg, &rl, NULL, of);
        fclose(of);
        size_t olen = 0;
        char *obuf = tmt_read_file(out_p, &olen);
        assert(obuf && strstr(obuf, "\"uri\": \"src/transfer%20%231.fst\"") != NULL);
        free(obuf);
        remove(out_p);
      } else {
        /* UnsafeOrStale: reject absolute, drive-letter, UNC, root-relative, traversal, control chars */
        assert(!tmt_sarif_encode_relative_uri("/abs/path.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("\\rootrel\\a.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("//server/share/a.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("\\\\server\\share\\a.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("C:/foo/bar.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("C:\\foo\\bar.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("C:rel.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("../outside.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("src/../outside.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("src/bad\x01.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri(".", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_relative_uri("", uri, sizeof(uri)));

        /* tmt_sarif_encode_uri allows POSIX/Windows absolute as file:/// URI but still rejects UNC/traversal */
        assert(tmt_sarif_encode_uri("/tmp/a #1.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "file:///tmp/a%20%231.fst") == 0);
        assert(tmt_sarif_encode_uri("C:\\work\\a #1.fst", uri, sizeof(uri)));
        assert(strcmp(uri, "file:///C:/work/a%20%231.fst") == 0);
        assert(!tmt_sarif_encode_uri("//server/share/a.fst", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_uri("/tmp/../etc/passwd", uri, sizeof(uri)));
        assert(!tmt_sarif_encode_uri("\\rootrel\\a.fst", uri, sizeof(uri)));

        /* emit_sarif must NOT leak raw invalid/UNC/control-char paths when encoding fails */
        tmt_config_init(cfg);
        cfg->format = TMT_FMT_SARIF;
        tmt_trial_result bad_item;
        memset(&bad_item, 0, sizeof(bad_item));
        snprintf(bad_item.mutant.finding_id, sizeof(bad_item.mutant.finding_id), "tmt-baduri00000000");
        snprintf(bad_item.mutant.file, sizeof(bad_item.mutant.file), "//evil-host/share/secret.fst");
        snprintf(bad_item.mutant.canonical_file, sizeof(bad_item.mutant.canonical_file), "//evil-host/share/secret.fst");
        bad_item.mutant.cand.edit.line = 1;
        bad_item.mutant.cand.edit.col = 1;
        bad_item.mutant.cand.rule_id = 2;
        snprintf(bad_item.mutant.original_text, sizeof(bad_item.mutant.original_text), ">=");
        snprintf(bad_item.mutant.replacement_text, sizeof(bad_item.mutant.replacement_text), ">");
        bad_item.verdict = 2;
        tmt_result_list brl = { &bad_item, 1, 1 };
        const char *bad_out_p = "build/test_v110_sarif_bad.json";
        FILE *bof = fopen(bad_out_p, "wb");
        assert(bof != NULL);
        tmt_report_emit_ex(cfg, &brl, NULL, bof);
        fclose(bof);
        size_t bolen = 0;
        char *bobuf = tmt_read_file(bad_out_p, &bolen);
        assert(bobuf && strstr(bobuf, "\"locations\": []") != NULL && strstr(bobuf, "evil-host") == NULL);
        free(bobuf);
        remove(bad_out_p);
      }
    } else if (strcmp(feat, "TextFindingId") == 0) {
      tmt_config_init(cfg);
      cfg->format = TMT_FMT_TEXT;
      cfg->verbose = (strcmp(mode, "VerboseOrSummary") == 0);
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-aabbccdd11223344");
      snprintf(item.mutant.file, sizeof(item.mutant.file), "Demo.fst");
      item.mutant.cand.edit.line = 10;
      item.mutant.cand.edit.col = 7;
      item.mutant.cand.rule_id = 1;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), "gte");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), "gt");
      item.verdict = 2;
      item.suppressed_by_baseline = cfg->verbose;
      tmt_result_list rl = { &item, 1, 1 };
      const char *out_p = "build/test_v110_text.txt";
      FILE *of = fopen(out_p, "wb");
      assert(of != NULL);
      tmt_report_emit_ex(cfg, &rl, NULL, of);
      fclose(of);
      size_t olen = 0;
      char *obuf = tmt_read_file(out_p, &olen);
      assert(obuf && strstr(obuf, "[tmt-aabbccdd11223344]") != NULL);
      if (cfg->verbose) {
        assert(strstr(obuf, "SUPPRESSED") != NULL);
      } else {
        assert(strstr(obuf, "SPEC GAP") != NULL);
      }
      free(obuf);
      remove(out_p);
    } else if (strcmp(feat, "PriorMergeHash") == 0) {
      const char *r1 = "build/test_v110_r1.json";
      const char *r2 = "build/test_v110_r2.json";
      const char *j1 = (strcmp(pc, "UnsafeOrStale") == 0)
        ? "{\"results\":[{\"id\":\"tmt-same1\",\"verdict\":\"proof_killed\"},{\"id\":\"tmt-same2\",\"verdict\":\"proof_killed\",\"fileHash\":\"0000000000000001\"}]}"
        : "{\"results\":[{\"id\":\"tmt-same1\",\"verdict\":\"spec_gap\",\"testRan\":true,\"testFailed\":true,\"fileHash\":\"1111222233334444\"}]}";
      const char *j2 = (strcmp(pc, "UnsafeOrStale") == 0)
        ? "{\"results\":[{\"id\":\"tmt-same1\",\"verdict\":\"proof_killed\",\"fileHash\":\"abcdef0123456789\"},{\"id\":\"tmt-same2\",\"verdict\":\"proof_killed\",\"fileHash\":\"fedcba9876543210\"}]}"
        : "{\"results\":[{\"id\":\"tmt-same1\",\"verdict\":\"proof_killed\",\"fileHash\":\"1111222233334444\"}]}";
      assert(tmt_write_file(r1, j1, strlen(j1)));
      assert(tmt_write_file(r2, j2, strlen(j2)));
      tmt_result_index pk = {0};
      char perr[256] = "";
      assert(tmt_prior_report_load_killed(r1, &pk, perr, sizeof(perr)));
      assert(tmt_prior_report_load_killed(r2, &pk, perr, sizeof(perr)));
      if (strcmp(pc, "UnsafeOrStale") == 0) {
        /* Distinct (id, fileHash) entries are preserved so stale/missing hashes never shadow fresh ones */
        assert(pk.rows.count == 4);
        bool found_fresh1 = false, found_fresh2 = false;
        for (size_t k = 0; k < pk.rows.count; k++) {
          if (strcmp(pk.rows.items[k].mutant.finding_id, "tmt-same1") == 0 &&
              strcmp(pk.rows.items[k].mutant.file_hash, "abcdef0123456789") == 0) found_fresh1 = true;
          if (strcmp(pk.rows.items[k].mutant.finding_id, "tmt-same2") == 0 &&
              strcmp(pk.rows.items[k].mutant.file_hash, "fedcba9876543210") == 0) found_fresh2 = true;
        }
        assert(found_fresh1 && found_fresh2);
      } else {
        /* Same (id, fileHash) deduplicates and upgrades to proof_killed */
        assert(pk.rows.count == 1 && pk.rows.items[0].verdict == 1);
      }
      free(pk.heads); free(pk.rows.items);
      remove(r1);
      remove(r2);
    } else if (strcmp(feat, "CheckpointSummary") == 0) {
      tmt_config_init(cfg);
      cfg->format = (strcmp(fmt, "Json") == 0) ? TMT_FMT_JSON
                  : (strcmp(fmt, "Markdown") == 0) ? TMT_FMT_MARKDOWN : TMT_FMT_TEXT;
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-cp1");
      snprintf(item.mutant.file, sizeof(item.mutant.file), "Cp.fst");
      item.mutant.cand.edit.line = 5;
      item.mutant.cand.edit.col = 3;
      item.mutant.cand.rule_id = 2;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
      item.verdict = 1;
      tmt_result_list rl = { &item, 1, 1 };
      tmt_report_meta meta;
      memset(&meta, 0, sizeof(meta));
      meta.has_checkpoint = true;
      meta.checkpoint_reused = (strcmp(pc, "AllCached") == 0) ? 1 : 0;
      meta.baseline_skipped = (strcmp(pc, "AllCached") == 0);
      if (meta.baseline_skipped) snprintf(meta.baseline_skip_reason, sizeof(meta.baseline_skip_reason), "checkpoint");
      const char *out_p = "build/test_v110_cp_out.txt";
      FILE *of = fopen(out_p, "wb");
      assert(of != NULL);
      tmt_report_emit_ex(cfg, &rl, &meta, of);
      fclose(of);
      size_t olen = 0;
      char *obuf = tmt_read_file(out_p, &olen);
      assert(obuf != NULL);
      if (strcmp(pc, "AllCached") == 0) {
        if (cfg->format == TMT_FMT_JSON) {
          assert(strstr(obuf, "\"baselineSkipped\": true") != NULL);
          assert(strstr(obuf, "\"baselineSkipReason\": \"checkpoint\"") != NULL);
          assert(strstr(obuf, "\"reusedFromCheckpoint\": 1") != NULL);
        } else if (cfg->format == TMT_FMT_MARKDOWN) {
          assert(strstr(obuf, "| Reused (checkpoint) | 1 |") != NULL);
          assert(strstr(obuf, "| Baseline | skipped (checkpoint) |") != NULL);
        } else {
          assert(strstr(obuf, "reused 1 from checkpoint") != NULL);
          assert(strstr(obuf, "baseline skipped (checkpoint)") != NULL);
        }
      } else if (cfg->format == TMT_FMT_MARKDOWN) {
        assert(strstr(obuf, "| Baseline | skipped") == NULL);
      }
      free(obuf);
      remove(out_p);
    } else if (strcmp(feat, "MarkdownSummary") == 0) {
      tmt_config_init(cfg);
      cfg->format = TMT_FMT_MARKDOWN;
      cfg->markdown_summary = true;
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-mdsum1");
      snprintf(item.mutant.file, sizeof(item.mutant.file), "Sum.fst");
      item.mutant.cand.edit.line = 8;
      item.mutant.cand.edit.col = 4;
      item.mutant.cand.rule_id = 2;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
      item.verdict = 2;
      tmt_result_list rl = { &item, 1, 1 };
      tmt_report_meta meta;
      memset(&meta, 0, sizeof(meta));
      if (strcmp(pc, "AllCached") == 0) {
        meta.has_checkpoint = true;
        meta.checkpoint_reused = 1;
        meta.baseline_skipped = true;
        snprintf(meta.baseline_skip_reason, sizeof(meta.baseline_skip_reason), "checkpoint");
      }
      const char *out_p = "build/test_v110_mdsum.md";
      FILE *of = fopen(out_p, "wb");
      assert(of != NULL);
      tmt_report_emit_ex(cfg, &rl, &meta, of);
      fclose(of);
      size_t olen = 0;
      char *obuf = tmt_read_file(out_p, &olen);
      assert(obuf != NULL);
      assert(strstr(obuf, "<details>\n<summary>Per-File Summary (1 file)</summary>") != NULL);
      assert(strstr(obuf, "<details>\n<summary>Findings (1)</summary>") != NULL);
      assert(strstr(obuf, "</details>") != NULL);
      assert(strstr(obuf, "## Findings") == NULL);
      free(obuf);
      remove(out_p);
    } else if (strcmp(feat, "SamplePriorKilled") == 0) {
      char perr[256] = "";
      tmt_config_init(cfg);
      if (strcmp(mode, "Sampled") == 0) {
        char *argv_ok[] = {"tmfstar", "analyze", "--sample-prior-killed", "2", "--markdown-summary", "Demo.fst"};
        assert(tmt_config_parse_args(cfg, 6, argv_ok, perr, sizeof(perr)));
        assert(cfg->sample_prior_killed == 2 && cfg->markdown_summary);
        tmt_config_autodiscover(cfg);
        assert(cfg->format == TMT_FMT_MARKDOWN);
      } else {
        char *argv_bad1[] = {"tmfstar", "analyze", "--sample-prior-killed", "-1", "Demo.fst"};
        assert(!tmt_config_parse_args(cfg, 5, argv_bad1, perr, sizeof(perr)));
        tmt_config_init(cfg);
        char *argv_bad2[] = {"tmfstar", "analyze", "--sample-prior-killed", "1000001", "Demo.fst"};
        assert(!tmt_config_parse_args(cfg, 5, argv_bad2, perr, sizeof(perr)));
        /* --sample-prior-killed + --report-only must be rejected */
        tmt_config_init(cfg);
        char *argv_bad3[] = {"tmfstar", "analyze", "--report-only", "--sample-prior-killed", "1", "Demo.fst"};
        assert(!tmt_config_parse_args(cfg, 6, argv_bad3, perr, sizeof(perr)));
        assert(strstr(perr, "--report-only") != NULL);
        /* Option typo suggestions for new flags */
        const char *s1 = tmt_suggest_option_name("--markdown-summar");
        assert(s1 && strcmp(s1, "--markdown-summary") == 0);
        const char *s2 = tmt_suggest_option_name("--sample-prior-kille");
        assert(s2 && strcmp(s2, "--sample-prior-killed") == 0);
      }
    }
  }
  fclose(fp);
  assert(rows >= 16);

  /* Config file loading for markdownSummary and samplePriorKilled (including strict rejection) */
  const char *cfg_p = "build/test_v110_cfg.json";
  const char *cfg_j = "{\"testCmd\": \"samplePriorKilled\", \"markdownSummary\": true, \"samplePriorKilled\": 3}\n";
  assert(tmt_write_file(cfg_p, cfg_j, strlen(cfg_j)));
  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, cfg_p);
  assert(cfg->markdown_summary && cfg->sample_prior_killed == 3);
  remove(cfg_p);

  const char *cfg_bad_vals[] = {
    "{\"samplePriorKilled\": 1.5}\n",
    "{\"samplePriorKilled\": 1 2}\n",
    "{\"samplePriorKilled\": 1000001}\n",
    "{\"samplePriorKilled\": 999999999999999999999}\n"
  };
  for (size_t k = 0; k < 4; k++) {
    assert(tmt_write_file(cfg_p, cfg_bad_vals[k], strlen(cfg_bad_vals[k])));
    tmt_config_init(cfg);
    tmt_config_load_project_file(cfg, cfg_p);
    assert(cfg->config_load_failed && strstr(cfg->config_load_error, cfg_p) != NULL);
    remove(cfg_p);
  }

  free(cfg);
  printf("PASS: PICT v110-dogfood (%d rows + SARIF URI + text ID + prior merge + checkpoint summary + markdown-summary + sample-prior-killed)\n", rows);
}

static void test_v120_dogfood_fixes(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  int rows = 0;

  while (fgets(line, sizeof(line), fp)) {
    char *feat = strtok(line, "\t\r\n");
    char *fmt = strtok(NULL, "\t\r\n");
    char *src = strtok(NULL, "\t\r\n");
    char *tak = strtok(NULL, "\t\r\n");
    char *aud = strtok(NULL, "\t\r\n");
    if (!feat || !fmt || !src || !tak || !aud) continue;
    rows++;

    if (strcmp(feat, "ZeroFstDiagnostic") == 0) {
      const char *dir_p = "build/test_v120_zero_fst";
      tmt_rm_rf(dir_p);
      assert(tmt_mkdir_p(dir_p));
      char files[8][TMT_MAX_PATH];
      uint32_t fcnt = 0;
      bool ovf = false;
      tmt_collect_stats st;
      memset(&st, 0, sizeof(st));
      if (strcmp(src, "FstiOnly") == 0) {
        char fsti_p[TMT_MAX_PATH];
        snprintf(fsti_p, sizeof(fsti_p), "%s/Api.fsti", dir_p);
        assert(tmt_write_file(fsti_p, "module Api\nval f : int -> int\n", 30));
        assert(tmt_collect_fst_files_ex(dir_p, files, &fcnt, 8, &ovf, &st));
        assert(fcnt == 0 && st.fsti_count == 1 && st.explicit_fsti_targets == 0);
        memset(&st, 0, sizeof(st));
        assert(tmt_collect_fst_files_ex(fsti_p, files, &fcnt, 8, &ovf, &st));
        assert(fcnt == 0 && st.fsti_count == 1 && st.explicit_fsti_targets == 1);
      } else if (strcmp(src, "OtherFile") == 0) {
        char c_p[TMT_MAX_PATH];
        snprintf(c_p, sizeof(c_p), "%s/main.c", dir_p);
        assert(tmt_write_file(c_p, "int main(void){return 0;}\n", 26));
        assert(tmt_collect_fst_files_ex(c_p, files, &fcnt, 8, &ovf, &st));
        assert(fcnt == 0 && st.fsti_count == 0 && st.explicit_non_fst_targets == 1);
      } else if (strcmp(src, "SpecOnlyFst") == 0) {
        const char *spec_src = "module SpecOnly\nval f (x: int) : Tot bool\n";
        TmtPulseTypes_candidate cands[16];
        uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)spec_src, (uint32_t)strlen(spec_src),
                                                   cands, 16, false, false);
        assert(n == 0);
      }
      tmt_rm_rf(dir_p);
    } else if (strcmp(feat, "TestTimeoutClassification") == 0) {
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-1200120012001200");
      snprintf(item.mutant.file, sizeof(item.mutant.file), "Loop.fst");
      snprintf(item.mutant.canonical_file, sizeof(item.mutant.canonical_file), "Loop.fst");
      snprintf(item.mutant.enclosing_fn, sizeof(item.mutant.enclosing_fn), "wait_ready");
      item.mutant.cand.edit.line = 12;
      item.mutant.cand.edit.col = 9;
      item.mutant.cand.rule_id = 2;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), "<");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), "<=");
      snprintf(item.mutant.file_hash, sizeof(item.mutant.file_hash), "0123456789abcdef");

      bool is_l2 = (strcmp(src, "Layer2Timeout") == 0);
      bool as_killed = (strcmp(tak, "On") == 0);
      bool audit_ign = (strcmp(aud, "On") == 0);

      if (is_l2) {
        item.proof_passed = true;
        item.test_ran = true;
        item.test_timed_out = true;
        snprintf(item.detail, sizeof(item.detail),
                 "Layer 2 --test-cmd timed out after 2s (setup 0.1s, exec 2.0s)");
        if (audit_ign && as_killed) {
          item.test_failed = true;
          item.ignored_killable = true;
          item.verdict = 8;
        } else if (as_killed) {
          item.test_failed = true;
          item.verdict = 2;
        } else {
          item.test_failed = false;
          item.verdict = 7;
        }
      } else {
        /* Layer 1 F* timeout is ALWAYS verdict 7 even if --test-timeout-as-killed is set */
        item.proof_passed = false;
        item.test_ran = false;
        item.test_timed_out = false;
        item.verdict = 7;
        snprintf(item.detail, sizeof(item.detail), "F* verification timed out after 2s (stage 1: --admit_except)");
      }

      tmt_config_init(cfg);
      tmt_result_list rl = { &item, 1, 1 };
      const char *out_p = "build/test_v120_out.txt";
      if (strcmp(fmt, "Explain") == 0) {
        cfg->format = TMT_FMT_JSON;
        FILE *jf = fopen(out_p, "wb");
        assert(jf != NULL);
        tmt_report_emit_ex(cfg, &rl, NULL, jf);
        fclose(jf);
        size_t jlen = 0;
        char *jbuf = tmt_read_file(out_p, &jlen);
        assert(jbuf != NULL);
        const char *exp_p = "build/test_v120_exp.txt";
        cfg->format = TMT_FMT_TEXT;
        FILE *ef = fopen(exp_p, "wb");
        assert(ef != NULL);
        assert(tmt_explain_from_json(cfg, jbuf, jlen, "tmt-1200120012001200", ef, stderr) == 0);
        fclose(ef);
        size_t elen = 0;
        char *ebuf = tmt_read_file(exp_p, &elen);
        assert(ebuf != NULL);
        if (is_l2 && !as_killed) {
          assert(strstr(ebuf, "testTimedOut=true") != NULL);
          assert(strstr(ebuf, "--test-timeout-as-killed") != NULL);
        } else if (is_l2 && as_killed && !audit_ign) {
          assert(strstr(ebuf, "testTimedOut=true") != NULL);
          assert(strstr(ebuf, "Layer 2 test timeout") != NULL);
        } else if (is_l2 && as_killed && audit_ign) {
          assert(strstr(ebuf, "testTimedOut=true") != NULL);
          assert(strstr(ebuf, "audit-ignores") != NULL);
        } else if (!is_l2) {
          assert(strstr(ebuf, "F* verification timed out") != NULL);
          assert(strstr(ebuf, "testTimedOut=true") == NULL);
        }
        free(ebuf);
        free(jbuf);
        remove(exp_p);
        remove(out_p);
      } else {
        if (strcmp(fmt, "Json") == 0) cfg->format = TMT_FMT_JSON;
        else if (strcmp(fmt, "Markdown") == 0) cfg->format = TMT_FMT_MARKDOWN;
        else cfg->format = TMT_FMT_TEXT;
        FILE *of = fopen(out_p, "wb");
        assert(of != NULL);
        tmt_report_emit_ex(cfg, &rl, NULL, of);
        fclose(of);
        size_t olen = 0;
        char *obuf = tmt_read_file(out_p, &olen);
        assert(obuf != NULL);
        if (strcmp(fmt, "Json") == 0) {
          if (is_l2) {
            assert(strstr(obuf, "\"testTimedOut\":true") != NULL);
            assert(strstr(obuf, "\"testTimeout\": 1") != NULL);
          } else {
            assert(strstr(obuf, "\"testTimedOut\":true") == NULL);
            assert(strstr(obuf, "\"testTimeout\"") == NULL);
          }
          if (is_l2 && as_killed && !audit_ign) {
            assert(strstr(obuf, "\"verdict\":\"spec_gap\"") != NULL);
            assert(strstr(obuf, "\"testFailed\":true") != NULL);
          } else if (is_l2 && as_killed && audit_ign) {
            assert(strstr(obuf, "\"verdict\":\"ignored\"") != NULL);
            assert(strstr(obuf, "\"ignoredKillable\":true") != NULL);
          } else if (is_l2) {
            assert(strstr(obuf, "\"verdict\":\"timeout\"") != NULL);
          }
        } else if (strcmp(fmt, "Markdown") == 0) {
          if (is_l2) {
            assert(strstr(obuf, "| Test timeout | 1 |") != NULL);
            if (as_killed && !audit_ign) assert(strstr(obuf, "caught by Layer 2 test timeout") != NULL);
          } else {
            assert(strstr(obuf, "| Test timeout |") == NULL);
          }
        } else {
          if (is_l2) {
            assert(strstr(obuf, "1 test_timeout") != NULL);
            if (as_killed && !audit_ign) assert(strstr(obuf, "caught by Layer 2 test timeout") != NULL);
          } else {
            assert(strstr(obuf, "test_timeout") == NULL);
          }
        }
        free(obuf);
        remove(out_p);
      }
    } else if (strcmp(feat, "SurvivedIgnoreHint") == 0) {
      tmt_trial_result item;
      memset(&item, 0, sizeof(item));
      snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-5555666677778888");
      snprintf(item.mutant.file, sizeof(item.mutant.file), "Surv.fst");
      item.mutant.cand.edit.line = 7;
      item.mutant.cand.edit.col = 11;
      item.mutant.cand.rule_id = 2;
      snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
      snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
      item.proof_passed = true;
      item.test_ran = true;
      item.test_failed = false;
      item.verdict = 5;

      tmt_config_init(cfg);
      cfg->format = (strcmp(fmt, "Markdown") == 0) ? TMT_FMT_MARKDOWN : TMT_FMT_TEXT;
      tmt_result_list rl = { &item, 1, 1 };
      const char *out_p = "build/test_v120_surv.txt";
      FILE *of = fopen(out_p, "wb");
      assert(of != NULL);
      tmt_report_emit_ex(cfg, &rl, NULL, of);
      fclose(of);
      size_t olen = 0;
      char *obuf = tmt_read_file(out_p, &olen);
      assert(obuf != NULL);
      assert(strstr(obuf, "// tmt:ignore[infix-cmp-boundary@11:>] equivalent") != NULL);
      free(obuf);
      remove(out_p);
    }
  }
  fclose(fp);
  assert(rows >= 15);

  /* Config, CLI flag, typo suggestion, checkpoint round-trip, and prior-report testTimedOut */
  tmt_config_init(cfg);
  char perr[256] = "";
  char *av_flag[] = { "targeted-mutation-fstar", "analyze", "--test-timeout-as-killed", "a.fst" };
  assert(tmt_config_parse_args(cfg, 4, av_flag, perr, sizeof(perr)));
  assert(cfg->test_timeout_as_killed);

  const char *sugg = tmt_suggest_option_name("--test-timeout-as-kiled");
  assert(sugg != NULL && strcmp(sugg, "--test-timeout-as-killed") == 0);

  const char *cfg_p = "build/test_v120_cfg.json";
  assert(tmt_write_file(cfg_p, "{\"testTimeoutAsKilled\": true}\n", 30));
  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, cfg_p);
  assert(cfg->test_timeout_as_killed);
  remove(cfg_p);

  const char *cp_p = "build/test_v120_cp.jsonl";
  remove(cp_p);
  tmt_trial_result cp_in;
  memset(&cp_in, 0, sizeof(cp_in));
  snprintf(cp_in.mutant.finding_id, sizeof(cp_in.mutant.finding_id), "tmt-cp120");
  cp_in.verdict = 2;
  cp_in.proof_passed = true;
  cp_in.test_ran = true;
  cp_in.test_failed = true;
  cp_in.test_timed_out = true;
  assert(tmt_checkpoint_append_ex(cp_p, "ctx120", "pctx120", &cp_in, NULL));
  tmt_result_list cp_loaded = {0};
  size_t mis = 0;
  assert(tmt_checkpoint_load_ex(cp_p, "ctx120", "pctx120", false, &cp_loaded, &mis, NULL, NULL));
  assert(cp_loaded.count == 1 && cp_loaded.items[0].test_timed_out && cp_loaded.items[0].verdict == 2);
  free(cp_loaded.items);
  remove(cp_p);

  /* Legacy v0.11.0 checkpoint (no testTimedOut key): infer testTimedOut for Layer 2 timeout only */
  const char *legacy_cp =
    "{\"ctx\":\"ctx120\",\"id\":\"tmt-l1\",\"verdictCode\":7,\"verdict\":\"timeout\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false}\n"
    "{\"ctx\":\"ctx120\",\"id\":\"tmt-l2\",\"verdictCode\":7,\"verdict\":\"timeout\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false}\n";
  assert(tmt_write_file(cp_p, legacy_cp, strlen(legacy_cp)));
  tmt_result_list leg_loaded = {0};
  assert(tmt_checkpoint_load_ex(cp_p, "ctx120", "pctx120", false, &leg_loaded, &mis, NULL, NULL));
  assert(leg_loaded.count == 2);
  assert(!leg_loaded.items[0].test_timed_out && leg_loaded.items[1].test_timed_out);
  free(leg_loaded.items);
  remove(cp_p);

  /* explain with infraError=true + verdict=timeout + proofPassed=true + testRan=false must NOT say F* timed out */
  const char *infra_json =
    "{\"results\":[{\"id\":\"tmt-inf\",\"file\":\"A.fst\",\"line\":3,\"column\":5,\"rule\":\"infix-cmp-boundary/v1\","
    "\"original\":\"<\",\"replacement\":\"<=\",\"verdict\":\"timeout\",\"proofPassed\":true,\"testRan\":false,"
    "\"testFailed\":false,\"infraError\":true,\"detail\":\"failed to prepare isolated Layer 2 workspace\"}]}";
  tmt_config_init(cfg);
  cfg->format = TMT_FMT_TEXT;
  const char *inf_out = "build/test_v120_inf.txt";
  FILE *inf_fp = fopen(inf_out, "wb");
  assert(inf_fp != NULL);
  assert(tmt_explain_from_json(cfg, infra_json, strlen(infra_json), "tmt-inf", inf_fp, stderr) == 0);
  fclose(inf_fp);
  size_t ilen = 0;
  char *ibuf = tmt_read_file(inf_out, &ilen);
  assert(ibuf != NULL);
  assert(strstr(ibuf, "Infrastructure or setup error") != NULL);
  assert(strstr(ibuf, "F* verification timed out") == NULL);
  assert(strstr(ibuf, "failed to prepare isolated Layer 2 workspace") != NULL);
  free(ibuf);
  remove(inf_out);

  /* Text output sanitizes control chars (ESC, CR, LF) in detail (e.g. from external prior-report) */
  tmt_trial_result ctrl_item;
  memset(&ctrl_item, 0, sizeof(ctrl_item));
  snprintf(ctrl_item.mutant.finding_id, sizeof(ctrl_item.mutant.finding_id), "tmt-ctrl");
  snprintf(ctrl_item.mutant.file, sizeof(ctrl_item.mutant.file), "Ctrl.fst");
  ctrl_item.mutant.cand.edit.line = 2;
  ctrl_item.mutant.cand.edit.col = 4;
  ctrl_item.mutant.cand.rule_id = 2;
  snprintf(ctrl_item.mutant.original_text, sizeof(ctrl_item.mutant.original_text), "<");
  snprintf(ctrl_item.mutant.replacement_text, sizeof(ctrl_item.mutant.replacement_text), "<=");
  ctrl_item.verdict = 2;
  ctrl_item.proof_passed = true;
  ctrl_item.test_ran = true;
  ctrl_item.test_failed = true;
  ctrl_item.test_timed_out = true;
  snprintf(ctrl_item.detail, sizeof(ctrl_item.detail), "ok\nFAKE_LINE\r\x1b[31mRED");
  tmt_result_list ctrl_rl = { &ctrl_item, 1, 1 };
  tmt_config_init(cfg);
  cfg->format = TMT_FMT_TEXT;
  FILE *cf = fopen(inf_out, "wb");
  assert(cf != NULL);
  tmt_report_emit_ex(cfg, &ctrl_rl, NULL, cf);
  fclose(cf);
  char *cbuf = tmt_read_file(inf_out, &ilen);
  assert(cbuf != NULL);
  assert(strchr(cbuf, '\x1b') == NULL);
  assert(strstr(cbuf, "\\x1b[31mRED") != NULL);
  assert(strstr(cbuf, "\nFAKE_LINE") == NULL);
  free(cbuf);

  /* Markdown output also sanitizes control chars (ESC, BS, CR, LF) in detail */
  tmt_config_init(cfg);
  cfg->format = TMT_FMT_MARKDOWN;
  snprintf(ctrl_item.detail, sizeof(ctrl_item.detail), "ok\nFAKE\b\x1b[31mRED");
  cf = fopen(inf_out, "wb");
  assert(cf != NULL);
  tmt_report_emit_ex(cfg, &ctrl_rl, NULL, cf);
  fclose(cf);
  cbuf = tmt_read_file(inf_out, &ilen);
  assert(cbuf != NULL);
  assert(strchr(cbuf, '\x1b') == NULL && strchr(cbuf, '\b') == NULL);
  assert(strstr(cbuf, "\\\\x08\\\\x1b\\[31mRED") != NULL);
  assert(strstr(cbuf, "\nFAKE") == NULL);
  free(cbuf);
  remove(inf_out);

  free(cfg);
  printf("PASS: PICT v120-dogfood (%d rows + zero-fst/.fsti + testTimedOut + --test-timeout-as-killed + survived ignore hint)\n", rows);
}

static void test_v130_dogfood_fixes(const char *pict_tsv) {
  FILE *fp = fopen(pict_tsv, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  /* 1. tmt_normalize_source_context: collapses outside whitespace, preserves string & char literals and F* type vars */
  char n1[160], n2[160], n3[160], n4[160];
  tmt_normalize_source_context("   let   x  =  \"a  b\"   &&  y   >=  10  ", n1, sizeof(n1));
  tmt_normalize_source_context("let x = \"a  b\" && y >= 10", n2, sizeof(n2));
  tmt_normalize_source_context("let x = \"a b\" && y >= 10", n3, sizeof(n3));
  assert(strcmp(n1, n2) == 0);
  assert(strcmp(n1, n3) != 0);
  tmt_normalize_source_context("  let f (#a:'a)  (c:char) =  c = ' '  &&  s = \"\\\"  \\\"\"  ", n4, sizeof(n4));
  assert(strcmp(n4, "let f (#a:'a) (c:char) = c = ' ' && s = \"\\\"  \\\"\"") == 0);

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  const char *out_path = "build/test_v130_out.tmp";
  const char *bl_path = "build/test_v130_bl.json";

  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    size_t l = strlen(line);
    while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
    if (l == 0) continue;
    const char *bl_mode = strtok(line, "\t\r\n");
    const char *sample_mode = strtok(NULL, "\t\r\n");
    const char *fmt_mode = strtok(NULL, "\t\r\n");
    const char *col_mode = strtok(NULL, "\t\r\n");
    const char *err_mode = strtok(NULL, "\t\r\n");
    assert(bl_mode && sample_mode && fmt_mode && col_mode && err_mode);

    tmt_config_init(cfg);
    if (strcmp(fmt_mode, "text") == 0) cfg->format = TMT_FMT_TEXT;
    else if (strcmp(fmt_mode, "json") == 0) cfg->format = TMT_FMT_JSON;
    else if (strcmp(fmt_mode, "markdown") == 0) cfg->format = TMT_FMT_MARKDOWN;
    else if (strcmp(fmt_mode, "sarif") == 0) cfg->format = TMT_FMT_SARIF;
    snprintf(cfg->test_cmd, sizeof(cfg->test_cmd), "true");
    snprintf(cfg->c_file, sizeof(cfg->c_file), "demo.c");
    snprintf(cfg->c_test_cmd, sizeof(cfg->c_test_cmd), "./demo");
    cfg->check_dependents = (rows % 2 == 0);

    tmt_trial_result item;
    memset(&item, 0, sizeof(item));
    snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-1300000000000001");
    snprintf(item.mutant.file, sizeof(item.mutant.file), "src/Demo.fst");
    snprintf(item.mutant.canonical_file, sizeof(item.mutant.canonical_file), "src/Demo.fst");
    snprintf(item.mutant.enclosing_fn, sizeof(item.mutant.enclosing_fn), "check_limit");
    snprintf(item.mutant.source_line, sizeof(item.mutant.source_line), "  if  label = \"a  b\" && x >= 18 then true");
    item.mutant.cand.edit.line = 12;
    item.mutant.cand.edit.col = (strcmp(col_mode, "present") == 0) ? 28 : 0;
    item.mutant.cand.rule_id = 2; /* infix-cmp-boundary/v1 */
    snprintf(item.mutant.original_text, sizeof(item.mutant.original_text), ">=");
    snprintf(item.mutant.replacement_text, sizeof(item.mutant.replacement_text), ">");
    item.verdict = 3; /* input_gap */
    item.proof_passed = true;
    item.test_ran = true;
    item.test_failed = false;
    item.has_witness = true;
    item.witness_val = 18;
    item.synthesized_threshold = 18;

    tmt_report_meta meta;
    memset(&meta, 0, sizeof(meta));
    meta.check_dependents = cfg->check_dependents;

    if (strcmp(err_mode, "infra_error") == 0 || strcmp(err_mode, "audit_ignore_infra") == 0) {
      item.infra_error = true;
      item.verdict = 7;
      meta.incomplete = true;
      if (strcmp(err_mode, "audit_ignore_infra") == 0) {
        item.mutant.cand.ignored = true;
        meta.audit_ignores = true;
      }
    } else if (strcmp(sample_mode, "agree_killed") == 0) {
      item.verdict = 1;
      item.proof_passed = false;
      item.has_witness = false;
      item.sampled_prior_killed = true;
      item.has_prior_killed = true;
      item.prior_verdict = 1;
      item.prior_proof_passed = false;
      meta.sampled_prior_killed = 1;
    } else if (strcmp(sample_mode, "disagree_gap") == 0) {
      item.sampled_prior_killed = true;
      item.has_prior_killed = true;
      item.prior_verdict = 1;
      item.prior_proof_passed = false;
      item.prior_disagreed = true;
      meta.sampled_prior_killed = 1;
      meta.sampled_prior_disagreed = 1;
    }

    /* Exercise baseline matching guard */
    tmt_baseline_entry bl;
    memset(&bl, 0, sizeof(bl));
    snprintf(bl.id, sizeof(bl.id), "tmt-1300000000000001");
    char mis_detail[256] = "";
    if (strcmp(bl_mode, "exact") == 0) {
      snprintf(bl.file, sizeof(bl.file), "src/Demo.fst");
      bl.line = 12;
      snprintf(bl.rule, sizeof(bl.rule), "infix-cmp-boundary/v1");
      snprintf(bl.original, sizeof(bl.original), ">=");
      snprintf(bl.replacement, sizeof(bl.replacement), ">");
      snprintf(bl.enclosing_fn, sizeof(bl.enclosing_fn), "check_limit");
      snprintf(bl.source_line, sizeof(bl.source_line), "if label = \"a  b\" && x >= 18 then true");
      assert(tmt_baseline_match_mutant(&bl, 1, &item.mutant, mis_detail, sizeof(mis_detail)) == TMT_BASELINE_MATCH);
      item.suppressed_by_baseline = true;
    } else if (strcmp(bl_mode, "legacy_id_only") == 0) {
      assert(tmt_baseline_match_mutant(&bl, 1, &item.mutant, mis_detail, sizeof(mis_detail)) == TMT_BASELINE_MATCH);
      item.suppressed_by_baseline = true;
    } else if (strcmp(bl_mode, "meta_mismatch") == 0) {
      snprintf(bl.file, sizeof(bl.file), "src/Demo.fst");
      bl.line = 12;
      snprintf(bl.rule, sizeof(bl.rule), "infix-cmp-boundary/v1");
      snprintf(bl.original, sizeof(bl.original), "<=");
      snprintf(bl.replacement, sizeof(bl.replacement), "<");
      assert(tmt_baseline_match_mutant(&bl, 1, &item.mutant, mis_detail, sizeof(mis_detail)) == TMT_BASELINE_MISMATCH);
      assert(strstr(mis_detail, "original mismatch") != NULL);
      meta.baseline_mismatched = 1;
    } else if (strcmp(bl_mode, "source_ws_norm") == 0) {
      snprintf(bl.file, sizeof(bl.file), "src/Demo.fst");
      bl.line = 12;
      snprintf(bl.source_line, sizeof(bl.source_line), "if   label = \"a  b\"   &&   x >= 18  then  true");
      assert(tmt_baseline_match_mutant(&bl, 1, &item.mutant, mis_detail, sizeof(mis_detail)) == TMT_BASELINE_MATCH);
      item.suppressed_by_baseline = true;
    } else if (strcmp(bl_mode, "source_literal_diff") == 0) {
      snprintf(bl.file, sizeof(bl.file), "src/Demo.fst");
      bl.line = 12;
      snprintf(bl.source_line, sizeof(bl.source_line), "if label = \"a b\" && x >= 18 then true");
      assert(tmt_baseline_match_mutant(&bl, 1, &item.mutant, mis_detail, sizeof(mis_detail)) == TMT_BASELINE_MISMATCH);
      assert(strstr(mis_detail, "sourceLine mismatch") != NULL);
      meta.baseline_mismatched = 1;
    }

    tmt_result_list rl = { &item, 1, 1 };
    FILE *of = fopen(out_path, "wb");
    assert(of != NULL);
    tmt_report_emit_ex(cfg, &rl, &meta, of);
    fclose(of);

    size_t olen = 0;
    char *obuf = tmt_read_file(out_path, &olen);
    assert(obuf != NULL);

    if (strcmp(fmt_mode, "json") == 0) {
      assert(strstr(obuf, "\"capabilities\":") != NULL);
      assert(strstr(obuf, "\"runner\": \"fstar+layer2\"") != NULL);
      assert(strstr(obuf, "\"operandRecording\": true") != NULL);
      assert(strstr(obuf, "\"thresholdSynthesis\": true") != NULL);
      assert(strstr(obuf, "\"reachability\": true") != NULL);
      if (meta.incomplete) {
        assert(strstr(obuf, "\"evaluation\": \"incomplete\"") != NULL);
        assert(strstr(obuf, "\"incomplete\": true") != NULL);
      }
      if (meta.baseline_mismatched > 0) {
        assert(strstr(obuf, "\"baselineMismatched\": 1") != NULL);
      }
      if (item.has_prior_killed) {
        assert(strstr(obuf, "\"priorKilled\":{\"verdict\":\"proof_killed\"") != NULL);
      }
      if (item.prior_disagreed) {
        assert(strstr(obuf, "\"priorDisagreed\":true") != NULL);
        assert(strstr(obuf, "\"sampledPriorDisagreed\": 1") != NULL);
      }
    } else if (strcmp(fmt_mode, "sarif") == 0 && !item.suppressed_by_baseline && item.verdict == 3) {
      assert(strstr(obuf, "Missing witness input = 18") != NULL);
      assert(strstr(obuf, "synthesized threshold = 18") != NULL);
      assert(strstr(obuf, "\"partialFingerprints\": {\"tmt/findingId/v1\": \"tmt-1300000000000001\"}") != NULL);
      assert(strstr(obuf, "\"properties\": {") != NULL);
      assert(strstr(obuf, "\"witness\": 18") != NULL);
      assert(strstr(obuf, "\"ignoreSelector\":") != NULL);
      if (strcmp(col_mode, "present") == 0) {
        assert(strstr(obuf, "\"startColumn\": 28") != NULL);
      } else {
        assert(strstr(obuf, "\"startColumn\"") == NULL);
      }
      if (item.prior_disagreed) {
        assert(strstr(obuf, "\"priorDisagreed\": true") != NULL);
        assert(strstr(obuf, "disagreed with current runner") != NULL);
      }
    } else if (strcmp(fmt_mode, "text") == 0 && !item.suppressed_by_baseline && item.verdict == 3) {
      if (strcmp(col_mode, "present") == 0) {
        assert(strstr(obuf, "src/Demo.fst:12:28") != NULL);
      } else {
        assert(strstr(obuf, "src/Demo.fst:12 ") != NULL);
        assert(strstr(obuf, "src/Demo.fst:12:0") == NULL);
      }
      if (item.prior_disagreed) {
        assert(strstr(obuf, "prior report: killed (proof_killed) (disagreed with current runner)") != NULL);
        assert(strstr(obuf, "1 sampled_prior_disagreed") != NULL);
      }
      if (meta.baseline_mismatched > 0) {
        assert(strstr(obuf, "1 baseline_mismatched") != NULL);
      }
    } else if (strcmp(fmt_mode, "markdown") == 0 && !item.suppressed_by_baseline && item.verdict == 3) {
      if (strcmp(col_mode, "present") == 0) {
        assert(strstr(obuf, "`src/Demo.fst:12:28`") != NULL);
      } else {
        assert(strstr(obuf, "`src/Demo.fst:12`") != NULL);
        assert(strstr(obuf, "src/Demo.fst:12:0") == NULL);
      }
      if (item.prior_disagreed) {
        assert(strstr(obuf, "Prior report: killed (`proof_killed`) (disagreed with current runner)") != NULL);
      }
    }

    free(obuf);
    rows++;
  }
  fclose(fp);
  assert(rows >= 37);

  /* 2. Baseline save & load roundtrip preserves enclosingFn, normalized sourceLine, and guards reason inheritance */
  tmt_trial_result save_item;
  memset(&save_item, 0, sizeof(save_item));
  snprintf(save_item.mutant.finding_id, sizeof(save_item.mutant.finding_id), "tmt-1300000000000002");
  snprintf(save_item.mutant.file, sizeof(save_item.mutant.file), "src/Demo.fst");
  snprintf(save_item.mutant.canonical_file, sizeof(save_item.mutant.canonical_file), "src/Demo.fst");
  snprintf(save_item.mutant.enclosing_fn, sizeof(save_item.mutant.enclosing_fn), "fn_new");
  snprintf(save_item.mutant.source_line, sizeof(save_item.mutant.source_line), "  delay   >=  30 ");
  save_item.mutant.cand.edit.line = 5;
  save_item.mutant.cand.edit.col = 9;
  save_item.mutant.cand.rule_id = 2;
  snprintf(save_item.mutant.original_text, sizeof(save_item.mutant.original_text), ">=");
  snprintf(save_item.mutant.replacement_text, sizeof(save_item.mutant.replacement_text), ">");
  save_item.verdict = 2;

  tmt_baseline_entry stale_prior;
  memset(&stale_prior, 0, sizeof(stale_prior));
  snprintf(stale_prior.id, sizeof(stale_prior.id), "tmt-1300000000000002");
  snprintf(stale_prior.file, sizeof(stale_prior.file), "src/Demo.fst");
  stale_prior.line = 5;
  snprintf(stale_prior.rule, sizeof(stale_prior.rule), "infix-cmp-boundary/v1");
  snprintf(stale_prior.original, sizeof(stale_prior.original), ">=");
  snprintf(stale_prior.replacement, sizeof(stale_prior.replacement), ">");
  snprintf(stale_prior.enclosing_fn, sizeof(stale_prior.enclosing_fn), "fn_old");
  snprintf(stale_prior.source_line, sizeof(stale_prior.source_line), "weight >= 2000");
  stale_prior.reason = (char *)"should NOT inherit across mismatched expression";

  remove(bl_path);
  tmt_result_list save_rl = { &save_item, 1, 1 };
  assert(tmt_baseline_save_ex(bl_path, &save_rl, &stale_prior, 1, false, NULL, NULL));

  tmt_baseline_entry loaded_bl[4];
  size_t loaded_cnt = 0;
  assert(tmt_baseline_load(bl_path, loaded_bl, &loaded_cnt, 4));
  assert(loaded_cnt == 1);
  assert(strcmp(loaded_bl[0].enclosing_fn, "fn_new") == 0);
  assert(strcmp(loaded_bl[0].source_line, "delay >= 30") == 0);
  assert(loaded_bl[0].reason && loaded_bl[0].reason[0] == '\0');
  tmt_baseline_free(loaded_bl, loaded_cnt);
  REMOVE_TEST_BASELINE(bl_path);

  /* 3. Long source line (>160 bytes) differing only after byte 160 MUST NOT match via sourceLineHash */
  const char *long_a = "module L\nlet f (x: int) : bool = x >= 18 && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && x < 100\n";
  const char *long_b = "module L\nlet f (x: int) : bool = x >= 18 && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && true && x < 200\n";
  tmt_file_index idx_a, idx_b;
  assert(tmt_file_index_build(&idx_a, long_a, strlen(long_a)));
  assert(tmt_file_index_build(&idx_b, long_b, strlen(long_b)));
  tmt_mutant ma, mb;
  memset(&ma, 0, sizeof(ma));
  memset(&mb, 0, sizeof(mb));
  snprintf(ma.finding_id, sizeof(ma.finding_id), "tmt-1300000000000003");
  snprintf(mb.finding_id, sizeof(mb.finding_id), "tmt-1300000000000003");
  tmt_file_index_source_line(&idx_a, 2, ma.source_line, sizeof(ma.source_line));
  tmt_file_index_source_line(&idx_b, 2, mb.source_line, sizeof(mb.source_line));
  tmt_hash_source_line_normalized(&idx_a, 2, ma.source_line_hash, sizeof(ma.source_line_hash));
  tmt_hash_source_line_normalized(&idx_b, 2, mb.source_line_hash, sizeof(mb.source_line_hash));
  assert(strcmp(ma.source_line, mb.source_line) == 0); /* truncated prefix is identical */
  assert(strcmp(ma.source_line_hash, mb.source_line_hash) != 0); /* full-line normalized hash differs */
  tmt_baseline_entry bl_long;
  memset(&bl_long, 0, sizeof(bl_long));
  snprintf(bl_long.id, sizeof(bl_long.id), "tmt-1300000000000003");
  snprintf(bl_long.source_line, sizeof(bl_long.source_line), "%s", ma.source_line);
  snprintf(bl_long.source_line_hash, sizeof(bl_long.source_line_hash), "%s", ma.source_line_hash);
  char long_mis[256] = "";
  assert(tmt_baseline_match_mutant(&bl_long, 1, &ma, long_mis, sizeof(long_mis)) == TMT_BASELINE_MATCH);
  assert(tmt_baseline_match_mutant(&bl_long, 1, &mb, long_mis, sizeof(long_mis)) == TMT_BASELINE_MISMATCH);
  assert(strstr(long_mis, "sourceLineHash mismatch") != NULL);
  tmt_file_index_free(&idx_a);
  tmt_file_index_free(&idx_b);

  /* 4. Malformed baseline metadata (wrong type / out-of-range line / truncated JSON / NUL escape) fails closed and is never promoted on save */
  const char *mal_bl = "build/test_v130_mal.json";
  const char *mal_json = "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-1300000000000004\",\"line\":999999999999,\"sourceLine\":123}]}";
  assert(tmt_write_file(mal_bl, mal_json, strlen(mal_json)));
  tmt_baseline_entry mal_entries[4];
  size_t mal_cnt = 0;
  assert(tmt_baseline_load(mal_bl, mal_entries, &mal_cnt, 4));
  assert(mal_cnt == 1 && mal_entries[0].malformed);
  tmt_mutant m_mal;
  memset(&m_mal, 0, sizeof(m_mal));
  snprintf(m_mal.finding_id, sizeof(m_mal.finding_id), "tmt-1300000000000004");
  assert(tmt_baseline_match_mutant(mal_entries, mal_cnt, &m_mal, long_mis, sizeof(long_mis)) == TMT_BASELINE_MISMATCH);
  assert(strstr(long_mis, "malformed") != NULL);
  /* Saving with merge_out_of_scope=true must NOT promote malformed entry into a valid entry */
  tmt_result_list empty_save_rl = { NULL, 0, 0 };
  size_t mal_pres = 0, mal_rem = 0;
  assert(tmt_baseline_save_ex(mal_bl, &empty_save_rl, mal_entries, mal_cnt, true, &mal_pres, &mal_rem));
  assert(mal_pres == 0 && mal_rem >= 1);
  tmt_baseline_free(mal_entries, mal_cnt);
  mal_cnt = 0;
  assert(tmt_baseline_load(mal_bl, mal_entries, &mal_cnt, 4));
  assert(mal_cnt == 0);
  tmt_baseline_free(mal_entries, mal_cnt);

  /* Truncated JSON object/array fails closed */
  const char *trunc_json = "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-1300000000000004\"";
  assert(tmt_write_file(mal_bl, trunc_json, strlen(trunc_json)));
  mal_cnt = 0;
  assert(tmt_baseline_load(mal_bl, mal_entries, &mal_cnt, 4));
  assert(mal_cnt == 1 && mal_entries[0].malformed);
  assert(tmt_baseline_match_mutant(mal_entries, mal_cnt, &m_mal, long_mis, sizeof(long_mis)) == TMT_BASELINE_MISMATCH);
  tmt_baseline_free(mal_entries, mal_cnt);

  /* Legacy line:0 entry remains valid across merge save/reload */
  const char *leg0_json = "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-1300000000000004\",\"file\":\"\",\"line\":0,\"rule\":\"\",\"original\":\"\",\"replacement\":\"\",\"reason\":\"legacy\"}]}";
  assert(tmt_write_file(mal_bl, leg0_json, strlen(leg0_json)));
  mal_cnt = 0;
  assert(tmt_baseline_load(mal_bl, mal_entries, &mal_cnt, 4));
  assert(mal_cnt == 1 && !mal_entries[0].malformed);
  assert(tmt_baseline_match_mutant(mal_entries, mal_cnt, &m_mal, long_mis, sizeof(long_mis)) == TMT_BASELINE_MATCH);
  tmt_baseline_free(mal_entries, mal_cnt);
  REMOVE_TEST_BASELINE(mal_bl);

  /* Multi-line string literal state is tracked across lines for sourceLineHash */
  const char *mls_a = "module M\nlet s = \"hello\n  a  b c\" in x >= 1\n";
  const char *mls_b = "module M\nlet s = \"hello\n  a b  c\" in x >= 1\n";
  tmt_file_index midx_a, midx_b;
  assert(tmt_file_index_build(&midx_a, mls_a, strlen(mls_a)));
  assert(tmt_file_index_build(&midx_b, mls_b, strlen(mls_b)));
  char mh_a[17], mh_b[17];
  tmt_hash_source_line_normalized(&midx_a, 3, mh_a, sizeof(mh_a));
  tmt_hash_source_line_normalized(&midx_b, 3, mh_b, sizeof(mh_b));
  assert(strcmp(mh_a, mh_b) != 0);
  tmt_file_index_free(&midx_a);
  tmt_file_index_free(&midx_b);

  /* 5. Same ID with different metadata across --baseline and disk file must NOT mix old reason into new entry */
  const char *mix_bl = "build/test_v130_mix.json";
  const char *disk_old = "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-1300000000000002\",\"file\":\"src/Demo.fst\",\"line\":5,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"enclosingFn\":\"fn_old\",\"sourceLine\":\"weight >= 2000\",\"reason\":\"OLD REASON\"}]}";
  assert(tmt_write_file(mix_bl, disk_old, strlen(disk_old)));
  tmt_baseline_entry new_no_reason;
  memset(&new_no_reason, 0, sizeof(new_no_reason));
  snprintf(new_no_reason.id, sizeof(new_no_reason.id), "tmt-1300000000000002");
  snprintf(new_no_reason.file, sizeof(new_no_reason.file), "src/Demo.fst");
  new_no_reason.line = 5;
  snprintf(new_no_reason.rule, sizeof(new_no_reason.rule), "infix-cmp-boundary/v1");
  snprintf(new_no_reason.original, sizeof(new_no_reason.original), ">=");
  snprintf(new_no_reason.replacement, sizeof(new_no_reason.replacement), ">");
  snprintf(new_no_reason.enclosing_fn, sizeof(new_no_reason.enclosing_fn), "fn_new");
  snprintf(new_no_reason.source_line, sizeof(new_no_reason.source_line), "delay >= 30");
  new_no_reason.reason = (char *)"";
  assert(tmt_baseline_save_ex(mix_bl, &save_rl, &new_no_reason, 1, false, NULL, NULL));
  tmt_baseline_entry mix_loaded[4];
  size_t mix_cnt = 0;
  assert(tmt_baseline_load(mix_bl, mix_loaded, &mix_cnt, 4));
  assert(mix_cnt == 1);
  assert(mix_loaded[0].reason && mix_loaded[0].reason[0] == '\0');
  tmt_baseline_free(mix_loaded, mix_cnt);
  REMOVE_TEST_BASELINE(mix_bl);

  /* 6. Missing current enclosingFn fails closed when baseline specifies enclosingFn */
  tmt_baseline_entry bl_fn;
  memset(&bl_fn, 0, sizeof(bl_fn));
  snprintf(bl_fn.id, sizeof(bl_fn.id), "tmt-1300000000000005");
  snprintf(bl_fn.enclosing_fn, sizeof(bl_fn.enclosing_fn), "expected_fn");
  tmt_mutant m_nofn;
  memset(&m_nofn, 0, sizeof(m_nofn));
  snprintf(m_nofn.finding_id, sizeof(m_nofn.finding_id), "tmt-1300000000000005");
  assert(tmt_baseline_match_mutant(&bl_fn, 1, &m_nofn, long_mis, sizeof(long_mis)) == TMT_BASELINE_MISMATCH);

  /* 7. explain --format json preserves full priorKilled evidence fields */
  const char *exp_pk_json =
    "{\"results\":[{\"id\":\"tmt-pk1\",\"file\":\"A.fst\",\"line\":4,\"column\":5,\"rule\":\"infix-cmp-boundary/v1\","
    "\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":true,"
    "\"testFailed\":false,\"priorKilled\":{\"verdict\":\"spec_gap\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":true},"
    "\"priorDisagreed\":true}]}";
  tmt_config_init(cfg);
  cfg->format = TMT_FMT_JSON;
  FILE *efp = fopen(out_path, "wb");
  assert(efp != NULL);
  assert(tmt_explain_from_json(cfg, exp_pk_json, strlen(exp_pk_json), "tmt-pk1", efp, stderr) == 0);
  fclose(efp);
  size_t elen = 0;
  char *ebuf = tmt_read_file(out_path, &elen);
  assert(ebuf != NULL);
  assert(strstr(ebuf, "\"priorKilled\": {\"verdict\": \"spec_gap\", \"proofPassed\": true, \"testRan\": true, \"testFailed\": true}") != NULL);
  assert(strstr(ebuf, "\"priorDisagreed\": true") != NULL);
  free(ebuf);

  /* 8. trace_baseline_failed disables trace capabilities in JSON; SARIF invocations reflects executionSuccessful */
  tmt_config_init(cfg);
  cfg->format = TMT_FMT_JSON;
  snprintf(cfg->c_file, sizeof(cfg->c_file), "demo.c");
  snprintf(cfg->c_test_cmd, sizeof(cfg->c_test_cmd), "./demo");
  tmt_report_meta fail_meta;
  memset(&fail_meta, 0, sizeof(fail_meta));
  fail_meta.trace_baseline_failed = true;
  tmt_result_list empty_rl = { NULL, 0, 0 };
  efp = fopen(out_path, "wb");
  assert(efp != NULL);
  tmt_report_emit_ex(cfg, &empty_rl, &fail_meta, efp);
  fclose(efp);
  ebuf = tmt_read_file(out_path, &elen);
  assert(ebuf != NULL);
  assert(strstr(ebuf, "\"runner\": \"fstar-proof-only\"") != NULL);
  assert(strstr(ebuf, "\"operandRecording\": false") != NULL);
  free(ebuf);

  cfg->format = TMT_FMT_SARIF;
  fail_meta.incomplete = true;
  efp = fopen(out_path, "wb");
  assert(efp != NULL);
  tmt_report_emit_ex(cfg, &empty_rl, &fail_meta, efp);
  fclose(efp);
  ebuf = tmt_read_file(out_path, &elen);
  assert(ebuf != NULL);
  assert(strstr(ebuf, "\"invocations\": [{\"executionSuccessful\": false") != NULL);
  assert(strstr(ebuf, "\"toolExecutionNotifications\"") != NULL);
  free(ebuf);

  remove(out_path);
  free(cfg);
  printf("PASS: PICT v130-dogfood (%d rows + baseline metadata guard + priorKilled/disagreed + SARIF properties/startColumn + capabilities)\n", rows);
}

static void test_v140_dogfood_fixes(const char *pict_tsv) {
  FILE *fp = fopen(pict_tsv, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  const char *out_path = "build/test_v140_out.tmp";
  const char *bl_path = "build/test_v140_bl.json";
  const char *cfg_path = "build/test_v140_cfg.json";
  const char *fix_dir = "build/test_v140_ws";
  tmt_rm_rf(fix_dir);
  assert(tmt_mkdir_p(fix_dir));

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);

  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char cp_mode[32] = "", bl_mode[32] = "", git_mode[32] = "";
    char diag_mode[32] = "", exp_mode[32] = "", gate_mode[32] = "";
    if (sscanf(line, "%31s\t%31s\t%31s\t%31s\t%31s\t%31s",
               cp_mode, bl_mode, git_mode, diag_mode, exp_mode, gate_mode) != 6) {
      continue;
    }

    /* 1. Checkpoint input / fixture / env hashing */
    if (strcmp(cp_mode, "fixture_txt_csv") == 0) {
      char txt_p[TMT_MAX_PATH], csv_p[TMT_MAX_PATH];
      snprintf(txt_p, sizeof(txt_p), "%s/ages.txt", fix_dir);
      snprintf(csv_p, sizeof(csv_p), "%s/cases.csv", fix_dir);
      assert(tmt_write_file(txt_p, "17\n18\n21\n", 9));
      assert(tmt_write_file(csv_p, "a,1\n", 4));
      uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), fix_dir, "", "", "");
      assert(tmt_write_file(txt_p, "21\n", 3));
      uint64_t h2 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), fix_dir, "", "", "");
      assert(h1 != h2);
      assert(tmt_write_file(csv_p, "a,2\n", 4));
      uint64_t h3 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), fix_dir, "", "", "");
      assert(h2 != h3);
    } else if (strcmp(cp_mode, "checkpoint_env") == 0) {
      assert(tmt_write_file(cfg_path, "{\"fstarArgs\": \"--note checkpointEnv\", \"checkpointEnv\": [\"STRICT\\u005fMODE\"]}\n", 76));
      tmt_config_init(cfg);
      tmt_config_load_project_file(cfg, cfg_path);
      assert(!cfg->config_load_failed);
      assert(cfg->checkpoint_env_count == 1);
      assert(strcmp(cfg->checkpoint_envs[0], "STRICT_MODE") == 0);
      assert(tmt_write_file(cfg_path, "{\"checkpointEnv\": [\"BAD=SECRET_VAL\"]}\n", 38));
      tmt_config_init(cfg);
      tmt_config_load_project_file(cfg, cfg_path);
      assert(cfg->config_load_failed);
      assert(strstr(cfg->config_load_error, "SECRET_VAL") == NULL);
      remove(cfg_path);
      tmt_config_init(cfg);
      char err[256] = "";
      char *argv_ok[] = {"tmfstar", "--checkpoint-env", "MY_FLAG", "a.fst"};
      assert(tmt_config_parse_args(cfg, 4, argv_ok, err, sizeof(err)));
      assert(cfg->checkpoint_env_count == 1 && strcmp(cfg->checkpoint_envs[0], "MY_FLAG") == 0);
      char *argv_bad[] = {"tmfstar", "--checkpoint-env", "A=SECRET_123", "a.fst"};
      assert(!tmt_config_parse_args(cfg, 4, argv_bad, err, sizeof(err)));
      assert(strstr(err, "SECRET_123") == NULL);
      char *argv_eq[] = {"tmfstar", "--checkpoint-env=A=SECRET_456", "a.fst"};
      assert(!tmt_config_parse_args(cfg, 3, argv_eq, err, sizeof(err)));
      assert(strstr(err, "SECRET_456") == NULL);
    } else if (strcmp(cp_mode, "missing_input") == 0) {
      uint64_t d1 = 0, s1 = 0, d2 = 0, s2 = 0, d3 = 0, s3 = 0;
      char empty_p[TMT_MAX_PATH];
      snprintf(empty_p, sizeof(empty_p), "%s/empty.dat", fix_dir);
      assert(tmt_write_file(empty_p, "", 0));
      assert(tmt_hash_file_digest("build/no_such_v140_file.dat", &d1, &s1) == TMT_HASH_MISSING);
      assert(tmt_hash_file_digest(empty_p, &d2, &s2) == TMT_HASH_OK && s2 == 0);
      assert(tmt_hash_file_digest(fix_dir, &d3, &s3) == TMT_HASH_ERROR);
    }

    /* 2. Baseline narrowing preservation (full -> targeted / incomplete / explicit replace) */
    if (strcmp(bl_mode, "full_to_targeted") == 0 || strcmp(bl_mode, "incomplete_run") == 0 ||
        strcmp(bl_mode, "replace_explicit") == 0) {
      tmt_baseline_entry prior[2];
      memset(prior, 0, sizeof(prior));
      snprintf(prior[0].id, sizeof(prior[0].id), "tmt-1400000000000001");
      snprintf(prior[0].file, sizeof(prior[0].file), "src/A.fst");
      prior[0].line = 5;
      snprintf(prior[0].rule, sizeof(prior[0].rule), "cmp-negation/v1"); /* full-only */
      snprintf(prior[0].original, sizeof(prior[0].original), ">=");
      snprintf(prior[0].replacement, sizeof(prior[0].replacement), "<");
      prior[0].reason = (char *)"full-only accepted";

      snprintf(prior[1].id, sizeof(prior[1].id), "tmt-1400000000000002");
      snprintf(prior[1].file, sizeof(prior[1].file), "src/A.fst");
      prior[1].line = 9;
      snprintf(prior[1].rule, sizeof(prior[1].rule), "infix-cmp-boundary/v1"); /* targeted */
      snprintf(prior[1].original, sizeof(prior[1].original), ">=");
      snprintf(prior[1].replacement, sizeof(prior[1].replacement), ">");
      prior[1].reason = (char *)"targeted accepted";

      tmt_result_list empty_rl = { NULL, 0, 0 };
      size_t preserved = 0, removed = 0;
      bool merge_oos = (strcmp(bl_mode, "incomplete_run") == 0);
      bool pres_full = (strcmp(bl_mode, "full_to_targeted") == 0);
      remove(bl_path);
      assert(tmt_baseline_save_scoped(bl_path, &empty_rl, prior, 2, merge_oos, pres_full, &preserved, &removed, NULL));
      if (strcmp(bl_mode, "full_to_targeted") == 0) {
        assert(preserved == 1 && removed == 1);
      } else if (strcmp(bl_mode, "incomplete_run") == 0) {
        assert(preserved == 2 && removed == 0);
      } else {
        assert(preserved == 0 && removed == 2);
      }
      REMOVE_TEST_BASELINE(bl_path);
    }

    /* 3. Report diagnostics (Markdown empty/incomplete, SARIF notifications, JSON gate) */
    tmt_config_init(cfg);
    tmt_report_meta meta;
    memset(&meta, 0, sizeof(meta));
    meta.has_gate = true;
    meta.gate_passed = (strcmp(gate_mode, "none") == 0);
    meta.gate_exit_code = meta.gate_passed ? 0 : 2;
    meta.gate_fail_on_gaps = (strcmp(gate_mode, "fail_on_gaps") == 0);
    meta.gate_fail_on_timeout = (strcmp(gate_mode, "fail_on_timeout") == 0);
    if (strcmp(gate_mode, "min_completion") == 0) {
      meta.gate_has_min_completion_rate = true;
      meta.gate_min_completion_rate = 90;
    }
    if (!meta.gate_passed) {
      snprintf(meta.gate_reasons[0], sizeof(meta.gate_reasons[0]), "%s", gate_mode);
      meta.gate_reason_count = 1;
    }

    tmt_result_list rl = { NULL, 0, 0 };
    if (strcmp(diag_mode, "complete_empty") == 0) {
      cfg->format = TMT_FMT_MARKDOWN;
    } else if (strcmp(diag_mode, "incomplete_empty") == 0) {
      cfg->format = TMT_FMT_MARKDOWN;
      meta.incomplete = true;
      meta.unevaluated_count = 3;
    } else if (strcmp(diag_mode, "baseline_failed_sarif") == 0) {
      cfg->format = TMT_FMT_SARIF;
      meta.baseline_failed = true;
      snprintf(meta.baseline_stage, sizeof(meta.baseline_stage), "test-cmd");
      snprintf(meta.baseline_error, sizeof(meta.baseline_error), "baseline --test-cmd failed (exit 1)");
    } else {
      cfg->format = TMT_FMT_JSON;
    }

    FILE *of = fopen(out_path, "wb");
    assert(of != NULL);
    tmt_report_emit_ex(cfg, &rl, &meta, of);
    fclose(of);
    size_t olen = 0;
    char *obuf = tmt_read_file(out_path, &olen);
    assert(obuf != NULL);

    if (strcmp(diag_mode, "complete_empty") == 0) {
      assert(strstr(obuf, "No mutation candidates were evaluated.") != NULL);
      assert(strstr(obuf, "No surviving mutation gaps.") == NULL);
    } else if (strcmp(diag_mode, "incomplete_empty") == 0) {
      assert(strstr(obuf, "No mutants were evaluated (incomplete run).") != NULL);
      assert(strstr(obuf, "No surviving mutation gaps.") == NULL);
    } else if (strcmp(diag_mode, "baseline_failed_sarif") == 0) {
      assert(strstr(obuf, "\"executionSuccessful\": false") != NULL);
      assert(strstr(obuf, "\"tmt/baseline-failed\"") != NULL);
      assert(strstr(obuf, "Baseline failed (test-cmd)") != NULL);
    } else {
      assert(strstr(obuf, "\"gate\": {") != NULL);
      assert(strstr(obuf, meta.gate_passed ? "\"passed\": true" : "\"passed\": false") != NULL);
      if (meta.gate_has_min_completion_rate) {
        assert(strstr(obuf, "\"minCompletionRate\": 90") != NULL);
      }
    }
    free(obuf);

    /* 4. explain on JSONL (single/multi) and Windows/POSIX path normalization */
    tmt_config_init(cfg);
    cfg->format = TMT_FMT_TEXT;
    const char *exp_data = NULL;
    const char *exp_query = "tmt-14000000000000aa";
    if (strcmp(exp_mode, "jsonl_single") == 0) {
      exp_data = "{\"id\":\"tmt-14000000000000aa\",\"file\":\"src/Sub.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}\n";
    } else if (strcmp(exp_mode, "jsonl_multi") == 0) {
      exp_data = "{\"id\":\"tmt-1400000000000000\",\"file\":\"src/Sub.fst\",\"line\":2,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\"<\",\"replacement\":\"<=\",\"verdict\":\"proof_killed\",\"proofPassed\":false,\"testRan\":false,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}\n"
                 "{\"id\":\"tmt-14000000000000aa\",\"file\":\"src/Sub.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}\n";
    } else if (strcmp(exp_mode, "win_posix_path") == 0) {
      exp_data = "{\"results\":[{\"id\":\"tmt-14000000000000aa\",\"file\":\"src\\\\Sub.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}]}";
      exp_query = "src/Sub.fst:4";
    } else {
      exp_data = "{\"results\":[{\"id\":\"tmt-14000000000000aa\",\"file\":\"src/Sub.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":true,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}]}";
    }
    of = fopen(out_path, "wb");
    assert(of != NULL);
    assert(tmt_explain_from_json(cfg, exp_data, strlen(exp_data), exp_query, of, NULL) == 0);
    fclose(of);
    obuf = tmt_read_file(out_path, &olen);
    assert(obuf != NULL && strstr(obuf, "tmt-14000000000000aa") != NULL);
    free(obuf);

    rows++;
  }
  fclose(fp);
  assert(rows >= 31);

  /* 5. Multi-line stderr excerpt skips leading blank lines */
  char excerpt[208] = "";
  tmt_extract_stderr_excerpt("\n  \n  AssertionError [ERR_ASSERTION]: boom\n  at test.fst:12\n", excerpt, sizeof(excerpt));
  assert(strstr(excerpt, "AssertionError [ERR_ASSERTION]: boom") != NULL);
  assert(strstr(excerpt, "at test.fst:12") != NULL);

  /* 6. tmt_rule_is_full_only_name covers rules 13..18 only */
  assert(!tmt_rule_is_full_only_name("infix-cmp-boundary/v1"));
  assert(tmt_rule_is_full_only_name("cmp-negation/v1"));
  assert(tmt_rule_is_full_only_name("boolean-rhs-negate/v1"));

  /* 7. Baseline boundary: exactly max_entries succeeds without malformed; max_entries+1 fails closed */
  {
    const char *lim_bl = "build/test_v140_lim_bl.json";
    assert(tmt_write_file(lim_bl, "{\"schemaVersion\":1,\"findings\":[\"tmt-0000000000000001\",\"tmt-0000000000000002\"]}\n", 79));
    tmt_baseline_entry lim_entries[2];
    size_t lim_cnt = 0;
    assert(tmt_baseline_load(lim_bl, lim_entries, &lim_cnt, 2));
    assert(lim_cnt == 2 && !lim_entries[0].malformed && !lim_entries[1].malformed);
    tmt_baseline_free(lim_entries, lim_cnt);
    /* 2 entries with max_entries=1 must fail closed */
    tmt_baseline_entry lim_one[1];
    assert(!tmt_baseline_load(lim_bl, lim_one, &lim_cnt, 1));
    assert(lim_cnt == 0);
    /* 7b. Truncated baseline file on disk must NOT be overwritten by save */
    const char *trunc_raw = "{\"schemaVersion\":1,\"findings\":[{\"id\":\"tmt-0000000000000001\"";
    assert(tmt_write_file(lim_bl, trunc_raw, strlen(trunc_raw)));
    tmt_result_list empty_rl2 = { NULL, 0, 0 };
    assert(!tmt_baseline_save_scoped(lim_bl, &empty_rl2, NULL, 0, true, false, NULL, NULL, NULL));
    size_t tlen = 0;
    char *tback = tmt_read_file(lim_bl, &tlen);
    assert(tback != NULL && strcmp(tback, trunc_raw) == 0);
    free(tback);
    REMOVE_TEST_BASELINE(lim_bl);
  }

  /* 8. SARIF incomplete fallback counts all unevaluated items (not capped at 1) */
  {
    tmt_config_init(cfg);
    cfg->format = TMT_FMT_SARIF;
    tmt_trial_result items3[3];
    memset(items3, 0, sizeof(items3));
    items3[0].unevaluated = true;
    items3[1].unevaluated = true;
    items3[2].unevaluated = true;
    tmt_result_list rl3 = { items3, 3, 3 };
    tmt_report_meta m3;
    memset(&m3, 0, sizeof(m3));
    FILE *of3 = fopen(out_path, "wb");
    assert(of3 != NULL);
    tmt_report_emit_ex(cfg, &rl3, &m3, of3);
    fclose(of3);
    size_t l3 = 0;
    char *b3 = tmt_read_file(out_path, &l3);
    assert(b3 != NULL && strstr(b3, "3 unevaluated mutant(s)") != NULL);
    free(b3);
  }

  /* 9. explain rejects concatenated JSONL without newline and prefers exact raw path over slash-normalized */
  {
    tmt_config_init(cfg);
    cfg->format = TMT_FMT_TEXT;
    const char *concat_jsonl =
      "{\"id\":\"tmt-1400000000000001\",\"file\":\"a.fst\",\"line\":1,\"column\":1,\"verdict\":\"survived\"}"
      "{\"id\":\"tmt-1400000000000002\",\"file\":\"a.fst\",\"line\":2,\"column\":1,\"verdict\":\"survived\"}";
    FILE *ofc = fopen(out_path, "wb");
    assert(ofc != NULL);
    assert(tmt_explain_from_json(cfg, concat_jsonl, strlen(concat_jsonl), "tmt-1400000000000001", ofc, NULL) == 1);
    fclose(ofc);

    const char *two_paths =
      "{\"results\":["
      "{\"id\":\"tmt-14000000000000a1\",\"file\":\"a\\\\b.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":false,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0},"
      "{\"id\":\"tmt-14000000000000a2\",\"file\":\"a/b.fst\",\"line\":4,\"column\":3,\"rule\":\"infix-cmp-boundary/v1\",\"original\":\">=\",\"replacement\":\">\",\"verdict\":\"survived\",\"proofPassed\":true,\"testRan\":false,\"testFailed\":false,\"suppressed\":false,\"durationMs\":1.0}"
      "]}";
    ofc = fopen(out_path, "wb");
    assert(ofc != NULL);
    assert(tmt_explain_from_json(cfg, two_paths, strlen(two_paths), "a/b.fst:4", ofc, NULL) == 0);
    fclose(ofc);
    size_t lp = 0;
    char *bp = tmt_read_file(out_path, &lp);
    assert(bp != NULL && strstr(bp, "tmt-14000000000000a2") != NULL);
    free(bp);
  }

  remove(out_path);
  tmt_rm_rf(fix_dir);
  free(cfg);
  printf("PASS: PICT v140-dogfood (%d rows + fixture/env checkpoint + baseline narrowing + SARIF/MD/JSONL explain + gate + stderr excerpt)\n", rows);
}

static void test_v141_eta_and_scope_diagnostics(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char *nl = strpbrk(line, "\r\n");
    if (nl) *nl = '\0';
    if (!line[0]) continue;
    char *cols[5];
    char *p = line;
    int nc = 0;
    while (nc < 5) {
      cols[nc++] = p;
      char *tab = strchr(p, '\t');
      if (!tab) break;
      *tab = '\0';
      p = tab + 1;
    }
    assert(nc == 5);
    const char *eta_mode = cols[0];
    const char *dur_bucket = cols[1];
    const char *workers_mode = cols[2];
    const char *quiet_mode = cols[3];
    const char *scope_diag = cols[4];

    /* 1. Duration formatting across all buckets */
    char fmt_buf[64];
    if (strcmp(dur_bucket, "sub_minute") == 0) {
      tmt_format_duration_eta(12.5, fmt_buf, sizeof(fmt_buf));
      assert(strcmp(fmt_buf, "12.5s") == 0);
    } else if (strcmp(dur_bucket, "minute_boundary") == 0) {
      tmt_format_duration_eta(59.96, fmt_buf, sizeof(fmt_buf));
      assert(strcmp(fmt_buf, "1m00s") == 0);
    } else if (strcmp(dur_bucket, "minutes") == 0) {
      tmt_format_duration_eta(185.0, fmt_buf, sizeof(fmt_buf));
      assert(strcmp(fmt_buf, "3m05s") == 0);
    } else if (strcmp(dur_bucket, "hour_boundary") == 0) {
      tmt_format_duration_eta(3599.6, fmt_buf, sizeof(fmt_buf));
      assert(strcmp(fmt_buf, "1h00m") == 0);
    } else if (strcmp(dur_bucket, "hours") == 0) {
      tmt_format_duration_eta(7325.0, fmt_buf, sizeof(fmt_buf));
      assert(strcmp(fmt_buf, "2h02m") == 0);
    }

    /* 2. Initial ETA estimation across modes, worker clamping, makespan lower bound, and quiet gating */
    uint32_t workers = 1;
    if (strcmp(workers_mode, "parallel") == 0) workers = 4;
    else if (strcmp(workers_mode, "clamped") == 0) workers = 8;
    bool is_quiet = (strcmp(quiet_mode, "on") == 0);

    double min_est = -1.0, max_est = -1.0;
    bool has_eta = false;
    if (strcmp(eta_mode, "fstar_only") == 0) {
      size_t ntrials = strcmp(workers_mode, "clamped") == 0 ? 2 : 4;
      double total_work = (double)ntrials * 3.0;
      has_eta = tmt_estimate_initial_eta_range(ntrials, 0, total_work, 3.0, true, 0.0, false, workers, &min_est, &max_est);
      assert(has_eta);
      double expected = strcmp(workers_mode, "single") == 0 ? 12.0 : 3.0;
      assert(min_est > expected - 0.01 && min_est < expected + 0.01);
      assert(max_est > expected - 0.01 && max_est < expected + 0.01);
    } else if (strcmp(eta_mode, "fstar_multi_file") == 0) {
      /* Asymmetric files: file A (1.0s x 1) + file B (10.0s x 1) -> makespan lower bound is 10.0s even with 2+ workers */
      size_t ntrials = strcmp(workers_mode, "clamped") == 0 ? 2 : 4;
      double total_work = strcmp(workers_mode, "clamped") == 0 ? 11.0 : 13.0; /* 10 + 1 (+ 1 + 1) */
      has_eta = tmt_estimate_initial_eta_range(ntrials, 0, total_work, 10.0, true, 0.0, false, workers, &min_est, &max_est);
      assert(has_eta);
      double expected = strcmp(workers_mode, "single") == 0 ? total_work : 10.0;
      assert(min_est > expected - 0.01 && min_est < expected + 0.01);
      assert(max_est > expected - 0.01 && max_est < expected + 0.01);
    } else if (strcmp(eta_mode, "retest_l2_only") == 0) {
      size_t ntrials = strcmp(workers_mode, "clamped") == 0 ? 2 : 4;
      has_eta = tmt_estimate_initial_eta_range(0, ntrials, 0.0, 0.0, false, 2.5, true, workers, &min_est, &max_est);
      assert(has_eta);
      double expected = strcmp(workers_mode, "single") == 0 ? 10.0 : 2.5;
      assert(min_est > expected - 0.01 && min_est < expected + 0.01);
      assert(max_est > expected - 0.01 && max_est < expected + 0.01);
    } else if (strcmp(eta_mode, "cache_dir_no_base") == 0) {
      has_eta = tmt_estimate_initial_eta_range(4, 0, 0.0, 0.0, false, 0.0, false, workers, &min_est, &max_est);
      assert(!has_eta);
    } else if (strcmp(eta_mode, "zero_to_run") == 0) {
      has_eta = tmt_estimate_initial_eta_range(0, 0, 0.0, 0.0, true, 1.0, true, workers, &min_est, &max_est);
      assert(!has_eta);
    }
    bool should_emit_eta = (!is_quiet && has_eta);
    if (is_quiet) assert(!should_emit_eta);

    /* 3. Scope diagnostics & --lines file path normalization */
    if (strcmp(scope_diag, "valid_match") == 0) {
      assert(tmt_line_file_matches("src/Demo.fst", "src/Demo.fst"));
      assert(tmt_line_file_matches("src/Demo.fst", "Demo.fst"));
    } else if (strcmp(scope_diag, "dot_slash_lines") == 0) {
      assert(tmt_line_file_matches("src/Demo.fst", "./src/Demo.fst"));
      assert(tmt_line_file_matches("./src/Demo.fst", "Demo.fst"));
#ifdef _WIN32
      assert(tmt_line_file_matches("src/Demo.fst", "src\\Demo.fst"));
#else
      assert(!tmt_line_file_matches("src/Demo.fst", "src\\Demo.fst"));
#endif
    } else if (strcmp(scope_diag, "unmatched_lines") == 0) {
      assert(!tmt_line_file_matches("src/Demo.fst", "src/Missing.fst"));
      assert(!tmt_line_file_matches("src/MyDemo.fst", "Demo.fst"));
    } else if (strcmp(scope_diag, "missing_target") == 0) {
      char dummy_files[2][TMT_MAX_PATH];
      uint32_t cnt = 0;
      bool ov = false;
      assert(!tmt_collect_fst_files_ex("build/nonexistent_v141_path.fst", dummy_files, &cnt, 2, &ov, NULL));
    } else if (strcmp(scope_diag, "empty_dir_single") == 0 || strcmp(scope_diag, "mixed_empty_dir") == 0) {
      const char *ed = "build/test_v141_empty_dir";
      assert(tmt_mkdir_p(ed));
      char dummy_files[2][TMT_MAX_PATH];
      uint32_t cnt = 0;
      bool ov = false;
      tmt_collect_stats st;
      memset(&st, 0, sizeof(st));
      assert(tmt_collect_fst_files_ex(ed, dummy_files, &cnt, 2, &ov, &st));
      assert(cnt == 0 && st.fsti_count == 0 && st.explicit_fsti_targets == 0 && st.explicit_non_fst_targets == 0);
      tmt_rm_rf(ed);
    }

    rows++;
  }
  fclose(fp);
  assert(rows >= 35);

  /* 4. Defensive boundary & nextafter / NaN / negative tests for ETA formatting */
  char b[64];
  tmt_format_duration_eta(-5.0, b, sizeof(b));
  assert(strcmp(b, "0.0s") == 0);
  tmt_format_duration_eta(0.0, b, sizeof(b));
  assert(strcmp(b, "0.0s") == 0);
  tmt_format_duration_eta(59.949999, b, sizeof(b));
  assert(strcmp(b, "59.9s") == 0);
  tmt_format_duration_eta(59.95, b, sizeof(b));
  assert(strcmp(b, "1m00s") == 0);
  tmt_format_duration_eta(3599.499999, b, sizeof(b));
  assert(strcmp(b, "59m59s") == 0);
  tmt_format_duration_eta(3599.5, b, sizeof(b));
  assert(strcmp(b, "1h00m") == 0);
  tmt_format_duration_eta(0.0 / 0.0, b, sizeof(b));
  assert(strcmp(b, "0.0s") == 0);
  tmt_format_duration_eta(1.0 / 0.0, b, sizeof(b));
  assert(strcmp(b, "0.0s") == 0);
  /* Null/zero-cap guards must not crash or clobber buffer */
  tmt_format_duration_eta(12.5, NULL, 16);
  b[0] = 'X';
  tmt_format_duration_eta(12.5, b, 0);
  assert(b[0] == 'X');

  /* ETA label range formatting (single vs range) */
  tmt_format_eta_label(12.0, 12.0, b, sizeof(b));
  assert(strcmp(b, "~12.0s") == 0);
  tmt_format_eta_label(4.0, 244.0, b, sizeof(b));
  assert(strcmp(b, "~4.0s..4m04s") == 0);

  /* Path normalization edge cases: dotfile, leading slash, repeated ./, empty/NULL, overlong rejection, POSIX backslash distinction */
  assert(tmt_line_file_matches(".hidden.fst", ".hidden.fst"));
  assert(!tmt_line_file_matches("hidden.fst", ".hidden.fst"));
  assert(!tmt_line_file_matches(".hidden.fst", "hidden.fst"));
  assert(tmt_line_file_matches("/abs/Demo.fst", "/abs/Demo.fst"));
  assert(tmt_line_file_matches("/abs/Demo.fst", "Demo.fst"));
  assert(tmt_line_file_matches("././src/Demo.fst", "src/Demo.fst"));
  assert(tmt_line_file_matches("src/Demo.fst", "./src/Demo.fst"));
  assert(!tmt_line_file_matches("src/Demo.fst", "./Demo.fst"));
  assert(!tmt_line_file_matches("src/Demo.fst", ""));
  assert(!tmt_line_file_matches("", "src/Demo.fst"));
  assert(!tmt_line_file_matches(NULL, "src/Demo.fst"));
  assert(!tmt_line_file_matches("src/Demo.fst", NULL));
#ifndef _WIN32
  assert(tmt_line_file_matches("src\\Demo.fst", "src\\Demo.fst"));
  assert(!tmt_line_file_matches("src\\Demo.fst", "src/Demo.fst"));
  assert(!tmt_line_file_matches("src/Demo.fst", "src\\Demo.fst"));
#endif
  char overlong_a[TMT_MAX_PATH + 32];
  char overlong_b[TMT_MAX_PATH + 32];
  memset(overlong_a, 'a', sizeof(overlong_a) - 2);
  overlong_a[sizeof(overlong_a) - 2] = '1';
  overlong_a[sizeof(overlong_a) - 1] = '\0';
  memcpy(overlong_b, overlong_a, sizeof(overlong_a));
  overlong_b[sizeof(overlong_b) - 2] = '2';
  assert(!tmt_line_file_matches(overlong_a, overlong_b));
  assert(!tmt_line_file_matches(overlong_a, overlong_a));

  /* Proof + Layer 2 baseline produces min..max range with makespan lower bound */
  double rmin = -1.0, rmax = -1.0;
  assert(tmt_estimate_initial_eta_range(4, 0, 4.0, 1.0, true, 60.0, true, 1, &rmin, &rmax));
  assert(rmin > 3.99 && rmin < 4.01);
  assert(rmax > 243.99 && rmax < 244.01);
  /* Mixed proof + L2-only trials when both baselines are present */
  assert(tmt_estimate_initial_eta_range(2, 2, 10.0, 5.0, true, 2.0, true, 2, &rmin, &rmax));
  assert(rmin > 6.99 && rmin < 7.01);
  assert(rmax > 8.99 && rmax < 9.01);
  /* Mixed proof + L2-only trials when L2 baseline missing -> false */
  assert(!tmt_estimate_initial_eta_range(2, 2, 10.0, 5.0, true, 0.0, false, 2, &rmin, &rmax));
  /* Zero workers clamped to 1 */
  assert(tmt_estimate_initial_eta_range(2, 0, 8.0, 4.0, true, 0.0, false, 0, &rmin, &rmax));
  assert(rmin > 7.99 && rmin < 8.01 && rmax > 7.99 && rmax < 8.01);
  /* Batch rounding: 3 equal 1.0s trials across 2 workers require 2 batches = 2.0s (not 1.5s) */
  assert(tmt_estimate_initial_eta_range(0, 3, 0.0, 0.0, false, 1.0, true, 2, &rmin, &rmax));
  assert(rmin > 1.99 && rmin < 2.01 && rmax > 1.99 && rmax < 2.01);

  printf("PASS: PICT v141-eta-scope (%d rows + ETA range/makespan/formatting + --lines normalization)\n", rows);
}

static void test_v151_cross_check_fixes(const char *tsv_path) {
  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[512];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */

  const char *ws = "build/test_v151_ws";
  tmt_rm_rf(ws);
  assert(tmt_mkdir_p("build/test_v151_ws/build"));
  assert(tmt_mkdir_p("build/test_v151_ws/docs.local"));
  assert(tmt_mkdir_p("build/test_v151_ws/src/build"));
  assert(tmt_mkdir_p("build/test_v151_ws/src/docs.local"));
  assert(tmt_mkdir_p("build/test_v151_ws/.fixtures"));
  assert(tmt_mkdir_p("build/test_v151_ws/.git"));
  assert(tmt_mkdir_p("build/test_v151_ws/src/dir[1]"));
  assert(tmt_mkdir_p("build/test_v151_ws/src/dir1"));

  assert(tmt_write_file("build/test_v151_ws/build/Skip.fst", "module Skip\nlet f (x: int) : bool = x > 0\n", 40));
  assert(tmt_write_file("build/test_v151_ws/docs.local/SkipDoc.fst", "module SkipDoc\nlet f (x: int) : bool = x > 0\n", 45));
  assert(tmt_write_file("build/test_v151_ws/src/build/Logic.fst", "module Logic\nlet f (x: int) : bool = x > 0\n", 43));
  assert(tmt_write_file("build/test_v151_ws/src/docs.local/KeepDoc.fst", "module KeepDoc\nlet f (x: int) : bool = x > 0\n", 45));
  assert(tmt_write_file("build/test_v151_ws/build/out.txt", "root-build-v1", 13));
  assert(tmt_write_file("build/test_v151_ws/src/build/data.txt", "nested-build-v1", 15));
  assert(tmt_write_file("build/test_v151_ws/.fixtures/expected.txt", "fixture-v1", 10));
  assert(tmt_write_file("build/test_v151_ws/.git/info.txt", "git-v1", 6));
#ifndef _WIN32
  assert(tmt_write_file("build/test_v151_ws/src/Case?.fst", "module CaseQ\nlet f (x: int) : bool = x > 0\n", 43));
#endif
  assert(tmt_write_file("build/test_v151_ws/src/Case1.fst", "module Case1\nlet f (x: int) : bool = x > 0\n", 43));
  assert(tmt_write_file("build/test_v151_ws/src/dir[1]/A.fst", "module A\nlet f (x: int) : bool = x > 0\n", 39));
  assert(tmt_write_file("build/test_v151_ws/src/dir1/A.fst", "module B\nlet f (x: int) : bool = x > 0\n", 39));

  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char *cols[8];
    int nc = 0;
    char *p = line;
    while (nc < 8 && p && *p) {
      cols[nc++] = p;
      char *tab = strchr(p, '\t');
      if (tab) { *tab = '\0'; p = tab + 1; }
      else {
        size_t l = strlen(p);
        while (l > 0 && (p[l - 1] == '\n' || p[l - 1] == '\r')) p[--l] = '\0';
        break;
      }
    }
    if (nc < 5) continue;
    const char *dir_layout = cols[0];
    const char *excl_pat = cols[1];
    const char *cp_delta = cols[2];

    /* A: directory discovery respects root-only build/docs.local skipping */
    char files[16][TMT_MAX_PATH];
    uint32_t fcnt = 0;
    bool ov = false;
    assert(tmt_collect_fst_files_in_root(ws, ws, files, &fcnt, 16, &ov, NULL));
    bool found_root_build = false, found_nested_build = false;
    bool found_root_docs = false, found_nested_docs = false;
    for (uint32_t i = 0; i < fcnt; i++) {
      if (strstr(files[i], "ws/build/Skip.fst")) found_root_build = true;
      if (strstr(files[i], "src/build/Logic.fst")) found_nested_build = true;
      if (strstr(files[i], "ws/docs.local/SkipDoc.fst")) found_root_docs = true;
      if (strstr(files[i], "src/docs.local/KeepDoc.fst")) found_nested_docs = true;
    }
    if (strcmp(dir_layout, "root_build") == 0) assert(!found_root_build);
    if (strcmp(dir_layout, "nested_src_build") == 0) assert(found_nested_build);
    if (strcmp(dir_layout, "root_docs_local") == 0) assert(!found_root_docs);
    if (strcmp(dir_layout, "nested_docs_local") == 0) assert(found_nested_docs);

    /* B: workspace test-input hash includes .fixtures and nested src/build, skips .git and root build */
    uint64_t h0 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), ws, NULL, NULL, NULL);
    if (strcmp(cp_delta, "dot_fixture_edit") == 0) {
      assert(tmt_write_file("build/test_v151_ws/.fixtures/expected.txt", "fixture-v2", 10));
      uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), ws, NULL, NULL, NULL);
      assert(h1 != h0);
      assert(tmt_write_file("build/test_v151_ws/.fixtures/expected.txt", "fixture-v1", 10));
    } else if (strcmp(cp_delta, "nested_build_edit") == 0) {
      assert(tmt_write_file("build/test_v151_ws/src/build/data.txt", "nested-build-v2", 15));
      uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), ws, NULL, NULL, NULL);
      assert(h1 != h0);
      assert(tmt_write_file("build/test_v151_ws/src/build/data.txt", "nested-build-v1", 15));
    } else if (strcmp(dir_layout, "dot_git") == 0) {
      assert(tmt_write_file("build/test_v151_ws/.git/info.txt", "git-v2", 6));
      uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), ws, NULL, NULL, NULL);
      assert(h1 == h0);
      assert(tmt_write_file("build/test_v151_ws/.git/info.txt", "git-v1", 6));
    } else if (strcmp(dir_layout, "root_build") == 0) {
      assert(tmt_write_file("build/test_v151_ws/build/out.txt", "root-build-v2", 13));
      uint64_t h1 = tmt_hash_workspace_test_inputs(tmt_fnv1a64_init(), ws, NULL, NULL, NULL);
      assert(h1 == h0);
      assert(tmt_write_file("build/test_v151_ws/build/out.txt", "root-build-v1", 13));
    }

    /* E: literal existing path exclude must not expand glob metacharacters */
    tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
    assert(cfg != NULL);
    tmt_config_init(cfg);
    snprintf(cfg->work_root, sizeof(cfg->work_root), "%s", ws);
    if (strcmp(excl_pat, "literal_qmark_file") == 0) {
#ifndef _WIN32
      snprintf(cfg->exclude_patterns[0], TMT_MAX_PATH, "src/Case?.fst");
      cfg->exclude_pattern_count = 1;
      assert(tmt_path_excluded(cfg, "build/test_v151_ws/src/Case?.fst", "src/Case?.fst"));
      assert(!tmt_path_excluded(cfg, "build/test_v151_ws/src/Case1.fst", "src/Case1.fst"));
#endif
    } else if (strcmp(excl_pat, "literal_dir") == 0 || strcmp(excl_pat, "literal_bracket_file") == 0) {
      snprintf(cfg->exclude_patterns[0], TMT_MAX_PATH, "src/dir[1]");
      cfg->exclude_pattern_count = 1;
      assert(tmt_path_excluded(cfg, "build/test_v151_ws/src/dir[1]/A.fst", "src/dir[1]/A.fst"));
      assert(!tmt_path_excluded(cfg, "build/test_v151_ws/src/dir1/A.fst", "src/dir1/A.fst"));
    } else if (strcmp(excl_pat, "glob_star") == 0) {
      snprintf(cfg->exclude_patterns[0], TMT_MAX_PATH, "src/Case*.fst");
      cfg->exclude_pattern_count = 1;
      assert(tmt_path_excluded(cfg, "build/test_v151_ws/src/Case1.fst", "src/Case1.fst"));
    }
    free(cfg);

    rows++;
  }
  fclose(fp);
  tmt_rm_rf(ws);
  assert(rows >= 30);

  /* Partial trace enrichment: never conclude UNREACHED or INPUT GAP from incomplete trace */
  {
    tmt_trace_entry pe;
    memset(&pe, 0, sizeof(pe));
    snprintf(pe.fst_file, sizeof(pe.fst_file), "src/Demo.fst");
    pe.fst_line = 10;
    pe.op = 4; /* >= */
    pe.rhs_const = true;
    pe.rhs_val = 10;
    pe.partial = true;

    /* Unreached site in partial trace must NOT set has_trace */
    tmt_trial_result r_unr;
    memset(&r_unr, 0, sizeof(r_unr));
    snprintf(r_unr.mutant.file, sizeof(r_unr.mutant.file), "src/Demo.fst");
    r_unr.mutant.cand.edit.line = 10;
    r_unr.mutant.cand.rule_id = 1;
    r_unr.mutant.cand.orig_kind = 4;
    pe.eval_count = 0;
    tmt_c_enrich_with_trace(&r_unr, &pe, 1);
    assert(!r_unr.has_trace);

    /* Reached without boundary in partial trace must NOT set has_witness (no false INPUT GAP) */
    tmt_trial_result r_nobnd;
    memset(&r_nobnd, 0, sizeof(r_nobnd));
    r_nobnd.mutant = r_unr.mutant;
    pe.eval_count = 1;
    pe.has_above = true;
    pe.min_above = 20;
    tmt_c_enrich_with_trace(&r_nobnd, &pe, 1);
    assert(r_nobnd.has_trace && r_nobnd.reached && !r_nobnd.diverged && !r_nobnd.has_witness);

    /* Reached WITH boundary in partial trace still does NOT conclude ASSERTION GAP (sibling site may be missing) */
    tmt_trial_result r_div;
    memset(&r_div, 0, sizeof(r_div));
    r_div.mutant = r_unr.mutant;
    pe.has_eq = true;
    tmt_c_enrich_with_trace(&r_div, &pe, 1);
    assert(r_div.has_trace && r_div.reached && !r_div.diverged && !r_div.has_witness);

    /* Non-partial trace with boundary DOES confirm ASSERTION GAP */
    tmt_trial_result r_full;
    memset(&r_full, 0, sizeof(r_full));
    r_full.mutant = r_unr.mutant;
    pe.partial = false;
    tmt_c_enrich_with_trace(&r_full, &pe, 1);
    assert(r_full.has_trace && r_full.reached && r_full.diverged);
  }

  /* Bare filename --exclude (no path separator or glob) preserves basename matching even if root file exists */
  {
    const char *ws2 = "build/test_v151_base_ws";
    tmt_rm_rf(ws2);
    assert(tmt_mkdir_p("build/test_v151_base_ws/src"));
    assert(tmt_write_file("build/test_v151_base_ws/Foo.fst", "module Foo\n", 11));
    assert(tmt_write_file("build/test_v151_base_ws/src/Foo.fst", "module SubFoo\n", 14));
    tmt_config *cfg2 = (tmt_config *)calloc(1, sizeof(tmt_config));
    assert(cfg2 != NULL);
    tmt_config_init(cfg2);
    snprintf(cfg2->work_root, sizeof(cfg2->work_root), "%s", ws2);
    snprintf(cfg2->exclude_patterns[0], TMT_MAX_PATH, "Foo.fst");
    cfg2->exclude_pattern_count = 1;
    assert(tmt_path_excluded(cfg2, "build/test_v151_base_ws/Foo.fst", "Foo.fst"));
    assert(tmt_path_excluded(cfg2, "build/test_v151_base_ws/src/Foo.fst", "src/Foo.fst"));
    free(cfg2);
    tmt_rm_rf(ws2);
  }

  printf("PASS: PICT v151-cross-check (%d rows + root-only skip + .fixtures hash + literal --exclude + partial trace)\n", rows);
}

/* spec_gap results killed by --test-cmd: summary count (text / Markdown / JSON)
   and the Layer 2 outcome suffix appended to `detail`. Rows come from
   verification/pict/spec-gap-killed-by-test.tsv. */
static void fill_l2_result(tmt_trial_result *r, const char *id, const char *layer2) {
  memset(r, 0, sizeof(*r));
  snprintf(r->mutant.file, sizeof(r->mutant.file), "A.fst");
  snprintf(r->mutant.finding_id, sizeof(r->mutant.finding_id), "%s", id);
  snprintf(r->mutant.original_text, sizeof(r->mutant.original_text), "18ul");
  snprintf(r->mutant.replacement_text, sizeof(r->mutant.replacement_text), "17ul");
  r->mutant.cand.edit.line = 10;
  r->mutant.cand.edit.col = 5;
  snprintf(r->detail, sizeof(r->detail), "F* proof accepted mutant");
  r->proof_passed = true;
  if (strcmp(layer2, "test_failed") == 0) {
    r->test_ran = true;
    r->test_failed = true;
  } else if (strcmp(layer2, "test_timeout_killed") == 0) {
    r->test_ran = true;
    r->test_failed = true;
    r->test_timed_out = true;
    snprintf(r->detail, sizeof(r->detail), "Layer 2 --test-cmd timed out after 2s (setup 0.0s, exec 2.0s)");
  } else if (strcmp(layer2, "test_passed") == 0) {
    r->test_ran = true;
  } else if (strcmp(layer2, "proof_killed") == 0) {
    r->proof_passed = false;
    snprintf(r->detail, sizeof(r->detail), "F* rejected mutant");
  }
  tmt_append_layer2_outcome(r->detail, sizeof(r->detail), r->test_ran, r->test_failed, r->test_timed_out);
  r->verdict = TmtPulseTypes_classify_verdict(false, false, r->proof_passed, r->test_ran, r->test_failed,
                                              false, false, false, false);
}

static void test_spec_gap_killed_by_test(const char *tsv_path) {
  /* detail suffix for each Layer 2 state */
  {
    tmt_trial_result r;
    fill_l2_result(&r, "d1", "test_failed");
    assert(strcmp(r.detail, "F* proof accepted mutant; --test-cmd failed (killed)") == 0);
    assert(r.verdict == 2);
    fill_l2_result(&r, "d2", "test_passed");
    assert(strcmp(r.detail, "F* proof accepted mutant; --test-cmd passed") == 0);
    assert(r.verdict == 5);
    fill_l2_result(&r, "d3", "no_test");
    assert(strcmp(r.detail, "F* proof accepted mutant") == 0);
    assert(r.verdict == 2);
    fill_l2_result(&r, "d4", "test_timeout_killed");
    assert(strstr(r.detail, "timed out after 2s") != NULL);
    assert(strstr(r.detail, "; --test-cmd timed out (killed)") != NULL);
    fill_l2_result(&r, "d5", "proof_killed");
    assert(strcmp(r.detail, "F* rejected mutant") == 0);
    /* a Layer 2 timeout not counted as killed (verdict timeout) keeps its detail */
    char to_detail[64] = "Layer 2 --test-cmd timed out after 2s";
    tmt_append_layer2_outcome(to_detail, sizeof(to_detail), true, false, true);
    assert(strcmp(to_detail, "Layer 2 --test-cmd timed out after 2s") == 0);
    /* empty detail gets the outcome without a leading separator */
    char empty[64] = "";
    tmt_append_layer2_outcome(empty, sizeof(empty), true, true, false);
    assert(strcmp(empty, "--test-cmd failed (killed)") == 0);
    /* a near-full detail keeps its text and is cut to fit, NUL-terminated */
    char full[32];
    memset(full, 'x', 24);
    memcpy(full + 24, "\xC3\xA9\xC3\xA9", 4); /* two 2-byte code points */
    full[28] = '\0';
    tmt_append_layer2_outcome(full, sizeof(full), true, false, false);
    assert(strlen(full) == sizeof(full) - 1);
    assert(memcmp(full + 24, "\xC3\xA9\xC3\xA9; -", 7) == 0);
    /* a detail with no room left is unchanged */
    char packed[8] = "abcdefg";
    tmt_append_layer2_outcome(packed, sizeof(packed), true, true, false);
    assert(strcmp(packed, "abcdefg") == 0);
  }

  FILE *fp = fopen(tsv_path, "r");
  assert(fp != NULL);
  char line[256];
  assert(fgets(line, sizeof(line), fp) != NULL); /* header */
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  const char *out_path = "build/test_spec_gap_killed.out";
  int rows = 0;
  while (fgets(line, sizeof(line), fp)) {
    char *cols[4];
    int nc = 0;
    char *p = line;
    while (nc < 4 && p && *p) {
      cols[nc++] = p;
      char *tab = strchr(p, '\t');
      if (tab) { *tab = '\0'; p = tab + 1; }
      else {
        size_t l = strlen(p);
        while (l > 0 && (p[l - 1] == '\n' || p[l - 1] == '\r')) p[--l] = '\0';
        break;
      }
    }
    if (nc < 4) continue;
    const char *layer2 = cols[0], *format = cols[1], *suppressed = cols[2], *companion = cols[3];
    rows++;

    tmt_trial_result items[2];
    size_t n = 0;
    fill_l2_result(&items[n++], "main", layer2);
    items[0].suppressed_by_baseline = (strcmp(suppressed, "yes") == 0);
    if (strcmp(companion, "spec_gap_no_test") == 0) fill_l2_result(&items[n++], "comp", "no_test");
    else if (strcmp(companion, "survived_test_passed") == 0) fill_l2_result(&items[n++], "comp", "test_passed");
    else if (strcmp(companion, "proof_killed") == 0) fill_l2_result(&items[n++], "comp", "proof_killed");
    tmt_result_list rl = { items, n, n };

    bool main_killed_by_test = (strcmp(layer2, "test_failed") == 0 || strcmp(layer2, "test_timeout_killed") == 0);
    bool main_spec_gap = (items[0].verdict == 2);
    bool main_supp = items[0].suppressed_by_baseline;
    bool comp_spec_gap = (n == 2 && items[1].verdict == 2);
    bool any_test_ran = items[0].test_ran || (n == 2 && items[1].test_ran);
    /* text/Markdown leave baselined results out of the verdict counts; JSON keeps them */
    bool json = (strcmp(format, "json") == 0);
    size_t want_killed = (main_killed_by_test && (json || !main_supp)) ? 1 : 0;
    size_t want_spec = ((main_spec_gap && (json || !main_supp)) ? 1 : 0) + (comp_spec_gap ? 1 : 0);

    tmt_config_init(cfg);
    cfg->format = json ? TMT_FMT_JSON : (strcmp(format, "markdown") == 0 ? TMT_FMT_MARKDOWN : TMT_FMT_TEXT);
    tmt_report_meta meta;
    memset(&meta, 0, sizeof(meta));
    FILE *of = fopen(out_path, "wb");
    assert(of != NULL);
    tmt_report_emit_ex(cfg, &rl, &meta, of);
    fclose(of);
    size_t olen = 0;
    char *obuf = tmt_read_file(out_path, &olen);
    assert(obuf != NULL);
    char want[128];
    if (json) {
      snprintf(want, sizeof(want), "\"specGap\": %zu,", want_spec);
      assert(strstr(obuf, want) != NULL);
      snprintf(want, sizeof(want), "\"specGapKilledByTest\": %zu", want_killed);
      assert(strstr(obuf, want) != NULL);
      if (strcmp(layer2, "test_failed") == 0) assert(strstr(obuf, "; --test-cmd failed (killed)\"") != NULL);
    } else if (cfg->format == TMT_FMT_TEXT) {
      snprintf(want, sizeof(want), "| %zu spec_gap |", want_spec);
      assert(strstr(obuf, want) != NULL);
      snprintf(want, sizeof(want), "| %zu spec_gap | %zu spec_gap_killed_by_test |", want_spec, want_killed);
      if (any_test_ran || want_killed > 0) assert(strstr(obuf, want) != NULL);
      else assert(strstr(obuf, "spec_gap_killed_by_test") == NULL);
    } else {
      snprintf(want, sizeof(want), "| Spec gap | %zu |\n", want_spec);
      assert(strstr(obuf, want) != NULL);
      snprintf(want, sizeof(want), "| Spec gap | %zu |\n| Spec gap (killed by --test-cmd) | %zu |\n",
               want_spec, want_killed);
      if (any_test_ran || want_killed > 0) assert(strstr(obuf, want) != NULL);
      else assert(strstr(obuf, "Spec gap (killed by --test-cmd)") == NULL);
    }
    free(obuf);
  }
  fclose(fp);
  free(cfg);
  remove(out_path);
  assert(rows >= 16);
  printf("PASS: PICT spec-gap-killed-by-test (%d rows + detail suffix)\n", rows);
}

/* Loads one configuration text and reports whether it was accepted. */
static bool load_config_text(tmt_config *cfg, const char *text, size_t len) {
  const char *path = "build/test_strict_cfg.json";
  assert(tmt_write_file(path, text, len));
  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, path);
  remove(path);
  assert(cfg->config_load_failed == (cfg->config_load_error[0] != '\0'));
  return !cfg->config_load_failed;
}

static void test_strict_config(void) {
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);

  /* Every key against every kind of value. S string, U integer, B boolean, L list. */
  static const struct { const char *key; char type; const char *sample; } keys[] = {
    {"$schema", 'S', "\"x\""}, {"fstar", 'S', "\"x\""}, {"krml", 'S', "\"x\""}, {"fstarArgs", 'S', "\"x\""},
    {"testCmd", 'S', "\"x\""}, {"testMode", 'S', "\"isolated\""}, {"afterAbnormalExit", 'S', "\"x\""},
    {"afterFailedTrial", 'S', "\"x\""}, {"cFile", 'S', "\"x\""}, {"cTestCmd", 'S', "\"x\""}, {"baseline", 'S', "\"x\""},
    {"include", 'L', "[\"x\"]"}, {"exclude", 'L', "[\"x\"]"}, {"checkpointInputs", 'L', "[\"x\"]"},
    {"checkpointEnv", 'L', "[\"x\"]"}, {"skipKilledFrom", 'L', "[\"x\"]"},
    {"z3rlimit", 'U', "7"}, {"timeout", 'U', "7"}, {"baselineTimeout", 'U', "7"}, {"killGrace", 'U', "7"},
    {"concurrency", 'U', "7"}, {"samplePriorKilled", 'U', "7"}, {"minCompletionRate", 'U', "7"},
    {"proofOnly", 'B', "true"}, {"auditIgnores", 'B', "true"}, {"cleanCreated", 'B', "true"},
    {"markdownSummary", 'B', "true"}, {"testTimeoutAsKilled", 'B', "true"}, {"failOnGaps", 'B', "true"},
    {"failOnSpecGaps", 'B', "true"}, {"failOnTimeout", 'B', "true"}, {"requireCandidates", 'B', "true"},
    {"checkDependents", 'B', "true"}, {"retest", 'B', "true"}, {"replaceBaseline", 'B', "true"},
    {"checkpointResetOnMismatch", 'B', "true"}
  };
  static const struct { const char *text; const char *types; } values[] = {
    {"\"x\"", "SL"}, {"[\"x\", \"y\"]", "L"}, {"[]", "L"}, {"7", "U"}, {"true", "B"}, {"false", "B"},
    {"null", ""}, {"-1", ""}, {"1.5", ""}, {"1e2", ""}, {"007", ""}, {"True", ""}, {"{}", ""},
    {"[7]", ""}, {"[\"x\", null]", ""}, {"[[\"x\"]]", ""}, {"[\"x\",]", ""}, {"[\"\"]", ""}, {"", ""}
  };
  char text[4096];
  for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
    int n = snprintf(text, sizeof(text), "{\"%s\": %s}", keys[k].key, keys[k].sample);
    assert(load_config_text(cfg, text, (size_t)n));
    for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
      bool want = strchr(values[v].types, keys[k].type) != NULL && values[v].types[0] != '\0';
      if (strcmp(keys[k].key, "testMode") == 0) want = false; /* "x" is not a mode */
      n = snprintf(text, sizeof(text), "{\"%s\": %s}", keys[k].key, values[v].text);
      if (load_config_text(cfg, text, (size_t)n) != want) {
        fprintf(stderr, "unexpected result for %s: %s\n", text, cfg->config_load_error);
        assert(false);
      }
    }
    n = snprintf(text, sizeof(text), "{\"%s\": %s, \"%s\": %s}", keys[k].key, keys[k].sample,
                 keys[k].key, keys[k].sample);
    assert(!load_config_text(cfg, text, (size_t)n) && strstr(cfg->config_load_error, "duplicate"));
  }

  /* Integer ranges, including values that would wrap in 32 or 64 bits. */
  static const struct { const char *key; const char *low_bad; const char *low; const char *high; const char *high_bad; } ranges[] = {
    {"z3rlimit", NULL, "0", "4294967295", "4294967296"},
    {"timeout", NULL, "0", "86400", "86401"},
    {"baselineTimeout", "0", "1", "86400", "86401"},
    {"killGrace", NULL, "0", "3600", "3601"},
    {"concurrency", "0", "1", "4294967295", "4294967296"},
    {"samplePriorKilled", NULL, "0", "1000000", "1000001"},
    {"minCompletionRate", NULL, "0", "100", "101"}
  };
  for (size_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); r++) {
    const char *vals[] = { ranges[r].low, ranges[r].high, ranges[r].low_bad, ranges[r].high_bad,
                           "4294967303", "18446744073709551623", "100000000000000000000000000000000000000007" };
    for (size_t v = 0; v < sizeof(vals) / sizeof(vals[0]); v++) {
      if (!vals[v]) continue;
      int n = snprintf(text, sizeof(text), "{\"%s\":%s}", ranges[r].key, vals[v]);
      assert(load_config_text(cfg, text, (size_t)n) == (v < 2));
      if (v >= 2) assert(strstr(cfg->config_load_error, "expected integer") != NULL);
    }
  }
  const char *limits = "{\"timeout\":86400,\"minCompletionRate\":100,\"killGrace\":3600}";
  assert(load_config_text(cfg, limits, strlen(limits)));
  assert(cfg->timeout_sec == 86400 && cfg->timeout_explicit);
  assert(cfg->min_completion_rate == 100 && cfg->has_min_completion_rate && cfg->kill_grace_sec == 3600);

  /* Defaults and values that reach the configuration. */
  assert(load_config_text(cfg, " { } \n", 6) && cfg->fail_on_gaps && !cfg->timeout_explicit);
  const char *full = "{\"failOnGaps\": false, \"include\": [\"a\", \"b\\u002fc\"], \"exclude\": \"*.gen.fst\",\n"
                     " \"testMode\": \"mutant-file\", \"testCmd\": \"grep \\\"failOnGaps\\\": x\", \"proofOnly\": true}";
  assert(load_config_text(cfg, full, strlen(full)));
  assert(!cfg->fail_on_gaps && cfg->proof_only && cfg->test_mode == TMT_TEST_MUTANT_FILE);
  assert(cfg->include_count == 2 && strcmp(cfg->includes[1], "b/c") == 0);
  assert(cfg->exclude_pattern_count == 1 && strcmp(cfg->exclude_patterns[0], "*.gen.fst") == 0);
  assert(strcmp(cfg->test_cmd, "grep \"failOnGaps\": x") == 0);

  /* Malformed documents. */
  static const char *const broken[] = {
    "", " ", "null", "[]", "\"x\"", "{", "}", "{\"timeout\"}", "{\"timeout\":}", "{\"timeout\" 5}", "{timeout:5}",
    "{\"timeout\":5,}", "{,\"timeout\":5}", "{\"timeout\":5 \"retest\":true}", "{\"timeout\":5}}", "{\"timeout\":5} x",
    "{\"timeout\":5}{}", "{\"fstar\":\"x}", "{\"fstar\":\"x\\\"}", "{\"fstar\":\"a\nb\"}", "{\"fstar\":\"\\q\"}",
    "{\"fstar\":\"\\u0000\"}", "{\"include\":[\"x\"", "{\"include\":[\"x\" \"y\"]}", "{\"timeout\":5 /* c */}",
    "{\"timeOut\":5}", "{\"\":5}", "{\"checkpointEnv\":[\"A=1\"]}", "{\"testMode\":\"Isolated\"}"
  };
  for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
    if (load_config_text(cfg, broken[i], strlen(broken[i]))) {
      fprintf(stderr, "accepted broken config %s\n", broken[i]);
      assert(false);
    }
  }
  assert(!load_config_text(cfg, "{\"timeout\":5}\0", 14)); /* a NUL byte must not end the document */

  /* Limits are errors instead of truncation. */
  for (int extra = 0; extra < 2; extra++) {
    int n = snprintf(text, sizeof(text), "{\"testCmd\":\"");
    memset(text + n, 'a', 1023 + (size_t)extra);
    n += 1023 + extra;
    n += snprintf(text + n, sizeof(text) - (size_t)n, "\"}");
    assert(load_config_text(cfg, text, (size_t)n) == (extra == 0));
    n = snprintf(text, sizeof(text), "{\"include\":[");
    for (int i = 0; i < TMT_MAX_INCLUDES + extra; i++) {
      n += snprintf(text + n, sizeof(text) - (size_t)n, "%s\"d%d\"", i ? "," : "", i);
    }
    n += snprintf(text + n, sizeof(text) - (size_t)n, "]}");
    assert(load_config_text(cfg, text, (size_t)n) == (extra == 0));
  }

  /* Each buffer accepts exactly capacity - 1 bytes. */
  const struct { const char *key; size_t cap; const char *value; } buffers[] = {
    {"fstar", sizeof(cfg->fstar_exe), cfg->fstar_exe}, {"krml", sizeof(cfg->krml_exe), cfg->krml_exe},
    {"fstarArgs", sizeof(cfg->fstar_args), cfg->fstar_args}, {"testCmd", sizeof(cfg->test_cmd), cfg->test_cmd},
    {"cFile", sizeof(cfg->c_file), cfg->c_file}, {"cTestCmd", sizeof(cfg->c_test_cmd), cfg->c_test_cmd},
    {"afterAbnormalExit", sizeof(cfg->after_abnormal_exit), cfg->after_abnormal_exit},
    {"afterFailedTrial", sizeof(cfg->after_failed_trial), cfg->after_failed_trial},
    {"baseline", sizeof(cfg->baseline_in), cfg->baseline_in},
    {"include", sizeof(cfg->includes[0]), cfg->includes[0]},
    {"exclude", sizeof(cfg->exclude_patterns[0]), cfg->exclude_patterns[0]},
    {"checkpointInputs", sizeof(cfg->checkpoint_inputs[0]), cfg->checkpoint_inputs[0]},
    {"checkpointEnv", sizeof(cfg->checkpoint_envs[0]), cfg->checkpoint_envs[0]},
    {"skipKilledFrom", sizeof(cfg->skip_killed_from[0]), cfg->skip_killed_from[0]}
  };
  for (size_t b = 0; b < sizeof(buffers) / sizeof(buffers[0]); b++) {
    for (size_t size = buffers[b].cap - 1; size <= buffers[b].cap; size++) {
      int n = snprintf(text, sizeof(text), "{\"%s\":\"", buffers[b].key);
      memset(text + n, 'a', size);
      n += (int)size;
      n += snprintf(text + n, sizeof(text) - (size_t)n, "\"}");
      assert(load_config_text(cfg, text, (size_t)n) == (size < buffers[b].cap));
      if (size < buffers[b].cap) assert(strlen(buffers[b].value) == size);
      else assert(strstr(cfg->config_load_error, "too long") != NULL);
    }
  }
  /* A value shorter than the default replaces all of it. */
  assert(load_config_text(cfg, "{\"fstar\":\"f\"}", 13) && strcmp(cfg->fstar_exe, "f") == 0);

  /* Keys without a field of their own, and unrelated integers, leave the rest unchanged. */
  tmt_config *defaults = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(defaults != NULL);
  tmt_config_init(defaults);
  memset(cfg, 0, sizeof(*cfg));
  assert(load_config_text(cfg, "{\"$schema\":\"x\"}", 15) && memcmp(cfg, defaults, sizeof(*cfg)) == 0);
  free(defaults);
  assert(load_config_text(cfg, "{\"killGrace\":7}", 15));
  assert(!cfg->timeout_explicit && !cfg->has_min_completion_rate);

  /* The document limit is 1 MiB. */
  char *large = (char *)malloc(1048577);
  assert(large != NULL);
  memset(large, ' ', 1048577);
  memcpy(large, "{}", 2);
  assert(load_config_text(cfg, large, 1048576));
  assert(!load_config_text(cfg, large, 1048577) && strstr(cfg->config_load_error, "exceeds 1 MiB"));
  free(large);

  /* Messages state what was expected. */
  static const struct { const char *text; const char *want; } messages[] = {
    {"{\"timeout\":true}", "invalid timeout in 'build/test_strict_cfg.json' line 1 (expected integer 0..86400)"},
    {"{\"retest\":1}", "(expected true or false)"}, {"{\"fstar\":1}", "(expected string)"},
    {"{\"include\":1}", "(expected string or array of strings)"},
    {"{\"include\":[1]}", "invalid include in"}, {"{\"include\":[1]}", "(expected string or array of strings)"},
    {"{\"include\":[", "invalid JSON"}, {"{\"include\":[#", "invalid JSON"},
    {"{\"timeout\":", "invalid JSON"}, {"{\"timeout\":#", "invalid JSON"},
    {"{\"timeOut\":5}", "unknown config key \"timeOut\" in"}
  };
  for (size_t m = 0; m < sizeof(messages) / sizeof(messages[0]); m++) {
    assert(!load_config_text(cfg, messages[m].text, strlen(messages[m].text)));
    if (!strstr(cfg->config_load_error, messages[m].want)) {
      fprintf(stderr, "%s: %s\n", messages[m].text, cfg->config_load_error);
      assert(false);
    }
  }
  /* A long unknown key is cut to 100 bytes, quote included. */
  for (int size = 98; size <= 99; size++) {
    char want[160];
    int n = snprintf(text, sizeof(text), "{\"%0*d\":1}", size, 0);
    assert(!load_config_text(cfg, text, (size_t)n));
    snprintf(want, sizeof(want), "unknown config key \"%0*d%s in", size, 0, size == 98 ? "\"" : "");
    assert(strstr(cfg->config_load_error, want) != NULL);
  }

  /* Characters. A truncated escape at the end of the file must not be read past (ASan). */
  static const struct { const char *body; const char *value; } strings[] = {
    {"\\uD83D\\uDE00", "\xF0\x9F\x98\x80"}, {"\\ud800\\udc00", "\xF0\x90\x80\x80"},
    {"\\uDBFF\\uDFFF.c", "\xF4\x8F\xBF\xBF.c"}, {"\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80"},
    {"\\u00e9\\u3042", "\xC3\xA9\xE3\x81\x82"}, {"\\u007F\\u07ff\\u0800\\uffff", "\x7F\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF"},
    {"\\\"\\\\\\/\\b\\f\\n\\r\\t", "\"\\/\b\f\n\r\t"}, {"\xED\x9F\xBF\xEE\x80\x80", "\xED\x9F\xBF\xEE\x80\x80"},
    {"\\u", NULL}, {"\\u1", NULL}, {"\\u12", NULL}, {"\\u123", NULL}, {"\\u12G4", NULL}, {"\\u0000", NULL}, {"\\q", NULL},
    {"\\uD83D", NULL}, {"\\uD83Dx", NULL}, {"\\uD83D\\u", NULL}, {"\\uD83D\\uDE0", NULL}, {"\\uD83D\\n", NULL},
    {"\\uD83D\\u0041", NULL}, {"\\uD83D\\uD83D", NULL}, {"\\uDE00", NULL}, {"\\uDE00\\uD83D", NULL},
    {"\xFF", NULL}, {"\x80", NULL}, {"\xC3", NULL}, {"\xC0\xAF", NULL}, {"\xC1\xBF", NULL}, {"\xE0\x9F\xBF", NULL},
    {"\xE3\x81", NULL}, {"\xED\xA0\x80", NULL}, {"\xF0\x8F\xBF\xBF", NULL}, {"\xF0\x9F\x98", NULL},
    {"\xF4\x90\x80\x80", NULL}, {"\xF5\x80\x80\x80", NULL}, {"\xC3x", NULL}
  };
  static const char *const string_forms[] = {
    "{\"fstar\":\"%s\"}", "{\"include\":[\"%s\"]}", "{\"fstar\":\"%s\"", "{\"include\":[\"%s\"", "{\"%s\"", "{\"%s\":1}"
  };
  for (size_t i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
    for (size_t f = 0; f < sizeof(string_forms) / sizeof(string_forms[0]); f++) {
      int n = snprintf(text, sizeof(text), string_forms[f], strings[i].body);
      bool accepted = load_config_text(cfg, text, (size_t)n);
      if (accepted != (f < 2 && strings[i].value != NULL)) {
        fprintf(stderr, "unexpected result for %s: %s\n", text, cfg->config_load_error);
        assert(false);
      }
      if (accepted) assert(strcmp(f == 0 ? cfg->fstar_exe : cfg->includes[0], strings[i].value) == 0);
      else if (!strings[i].value) assert(strstr(cfg->config_load_error, "invalid string escape or UTF-8") != NULL);
    }
  }

  /* One leading byte order mark is skipped. */
  assert(load_config_text(cfg, "\xEF\xBB\xBF{\"timeout\":7}", 16) && cfg->timeout_sec == 7);
  assert(!load_config_text(cfg, "\xEF\xBB\xBF\xEF\xBB\xBF{}", 8) && !load_config_text(cfg, "\xEF\xBB{}", 4));
  assert(!load_config_text(cfg, "\xEF\xBB\xBF", 3) && !load_config_text(cfg, "{}\xEF\xBB\xBF", 5));

  /* An unknown key cannot send control characters to the terminal or be cut inside a character. */
  static const struct { const char *key; const char *shown; } unknown[] = {
    {"a\x7F" "b", "\"a\\u007Fb\" in"}, {"a\xC2\x9B" "b", "\"a\\u009Bb\" in"}, {"\xC2\x80\xC2\xA0", "\"\\u0080\xC2\xA0\" in"},
    {"\xE2\x80\xAE" "b", "\"\\u202Eb\" in"}, {"\\u009b\\n", "\"\\u009b\\n\" in"}, {"\xE3\x81\x82", "\"\xE3\x81\x82\" in"}
  };
  for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
    int n = snprintf(text, sizeof(text), "{\"%s\":1}", unknown[i].key);
    assert(!load_config_text(cfg, text, (size_t)n));
    if (!strstr(cfg->config_load_error, unknown[i].shown)) {
      fprintf(stderr, "%s\n", cfg->config_load_error);
      assert(false);
    }
  }
  for (int size = 96; size <= 99; size++) {
    char want[160];
    int n = snprintf(text, sizeof(text), "{\"%0*d\xE3\x81\x82zz\":1}", size, 0);
    assert(!load_config_text(cfg, text, (size_t)n));
    snprintf(want, sizeof(want), "unknown config key \"%0*d%s in", size, 0, size == 96 ? "\xE3\x81\x82" : "");
    assert(strstr(cfg->config_load_error, want) != NULL);
  }

  /* Diagnostics name the key and line but never the value. */
  const char *lines = "\n{\n\"timeout\"\n:\n5,\n\n\"retest\":\n 1}";
  assert(!load_config_text(cfg, lines, strlen(lines)) && strstr(cfg->config_load_error, "line 8 (") != NULL);
  const char *secret = "{\"timeout\": 5,\n \"retest\": \"TOKEN123\"}";
  assert(!load_config_text(cfg, secret, strlen(secret)));
  assert(strstr(cfg->config_load_error, "retest") && strstr(cfg->config_load_error, "line 2 ("));
  assert(strstr(cfg->config_load_error, "TOKEN123") == NULL);

  tmt_config_init(cfg);
  tmt_config_load_project_file(cfg, "build/no_such_config.json");
  assert(cfg->config_load_failed && strstr(cfg->config_load_error, "cannot read"));
  free(cfg);
  puts("PASS: strict project configuration");
}

/* A decoded string is terminated even when the decoding fails. */
static void test_undecodable_strings(void) {
  static const struct { const char *json; bool ok; bool overflow; const char *want; } cases[] = {
    {"\"abc\"", true, false, "abc"}, {"\"\"", true, false, ""}, {"\"abcdefgh\"", true, true, "abcdefg"},
    {"\"abc\\q\"", false, false, ""}, {"\"abc\xff\"", false, false, ""}, {"\"abc\\uD800\"", false, false, ""},
    {"\"\\q\"", false, false, ""}, {"\"abcdefgh\\q\"", false, true, ""}
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char json[32], out[8];
    const uint32_t len = (uint32_t)strlen(cases[i].json);
    memcpy(json, cases[i].json, len + 1);
    memset(out, 'Z', sizeof(out));
    bool overflow = false;
    TmtPulseConfig_token tok = TmtPulseConfig_next_token((uint8_t *)json, len, 0);
    assert(tok.kind == TmtPulseConfig_tok_string && tok.stop == len);
    assert(cfg_read_json_string(json, len, tok, out, sizeof(out), &overflow) == cases[i].ok);
    assert(memchr(out, '\0', sizeof(out)) != NULL && strcmp(out, cases[i].want) == 0);
    assert(overflow == cases[i].overflow);
  }
  puts("PASS: strings that cannot be decoded");
}

static void test_exit_gate(void) {
  /* Rows are checkpoint, baseline output, stdout, stderr, lock and baseline input.
     Columns add ordinary inputs. Only pairs in encounter order are used. */
  static const char *reject[] = {"0111111", "0011101", "0000111", "0000111", "0000011", "0000000"};
  for (uint32_t i = 0; i < 6; i++) {
    for (uint32_t j = i + 1; j < 7; j++) {
      for (unsigned match = 0; match < 4; match++) {
        assert(TmtPulseTypes_output_collision(i, j, match & 1, match & 2) ==
               (match != 0 && reject[i][j] == '1'));
      }
    }
  }
  /* All inputs against an independent statement of the contract. */
  for (uint32_t code = 0; code < 32; code++) {
    assert(TmtPulseTypes_missing_include(code, 2, 20) == (code == 2 || code == 20));
  }
  for (unsigned bits = 0; bits < 16; bits++) {
    /* First ordinary line, or first error, never a startup message. */
    assert(TmtPulseTypes_prefer_diagnostic(bits & 1, bits & 2, bits & 4, bits & 8) ==
           (bits == 0 || bits == 8 || bits == 9));
  }
  for (uint32_t bits = 0; bits < 8; bits++) {
    bool tool = bits & 1, incomplete = bits & 2, gap = bits & 4;
    static const bool solver_failure[] = {false, true, false, true, false, true, true, true};
    assert(TmtPulseTypes_solver_failure(bits & 1, bits & 2, bits & 4) == solver_failure[bits]);
    static const uint32_t want[8] = {0, 1, 3, 1, 2, 1, 3, 1};
    assert(TmtPulseTypes_exit_code(0, tool, incomplete, gap) == want[bits]);
    assert(TmtPulseTypes_exit_code(2, tool, incomplete, gap) == 130);
    assert(TmtPulseTypes_exit_code(15, tool, incomplete, gap) == 143);
  }
  for (unsigned v = 0; v < 256; v++) {
    bool gap = v == 2 || v == 3 || v == 4 || v == 5;
    for (unsigned bits = 0; bits < 8; bits++) {
      bool suppressed = bits & 1, gaps = bits & 2, spec = bits & 4;
      assert(TmtPulseTypes_gap_fails_gate((uint8_t)v, suppressed, gaps, spec) ==
             (!suppressed && ((gaps && gap) || (spec && v == 2))));
    }
  }

  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  char err[256] = "";
#ifndef _WIN32
  /* Replace the checkpoint path after open. The actual descriptor is still
     attached to the protected input even though the new name is harmless. */
  strcpy(cfg->checkpoint_path, "build/swapped-checkpoint");
  strcpy(cfg->checkpoint_inputs[0], "build/protected-input");
  cfg->checkpoint_input_count = 1;
  FILE *opened = fopen(cfg->checkpoint_path, "w+");
  assert(opened && rename(cfg->checkpoint_path, cfg->checkpoint_inputs[0]) == 0);
  assert(tmt_write_file(cfg->checkpoint_path, "new", 3));
  assert(tmt_validate_output_paths(cfg, NULL, err, sizeof(err)));
  assert(!tmt_validate_output_paths(cfg, opened, err, sizeof(err)));
  assert(strstr(err, "collision"));
  fclose(opened);
  remove(cfg->checkpoint_path);
  remove(cfg->checkpoint_inputs[0]);
#endif
  char *off[] = {"tmfstar", "--fail-on-gaps", "--no-fail-on-gaps", "a.fst"};
  tmt_config_init(cfg);
  assert(cfg->fail_on_gaps);
  assert(tmt_config_parse_args(cfg, 4, off, err, sizeof(err)) && !cfg->fail_on_gaps);
  char *on[] = {"tmfstar", "--no-fail-on-gaps", "--fail-on-gaps", "a.fst"};
  tmt_config_init(cfg);
  assert(tmt_config_parse_args(cfg, 4, on, err, sizeof(err)) && cfg->fail_on_gaps);
  char *undo[] = {"tmfstar", "--undo-changes", "a.fst"};
  tmt_config_init(cfg);
  assert(!tmt_config_parse_args(cfg, 3, undo, err, sizeof(err)));
  assert(strstr(err, "--undo-changes is not implemented") != NULL);
  const char *sugg = tmt_suggest_option_name("--no-fail-on-gap");
  assert(sugg && strcmp(sugg, "--no-fail-on-gaps") == 0);
  free(cfg);
  puts("PASS: exit code gate");
}

static void test_cli_integers(void) {
  tmt_config *cfg = (tmt_config *)calloc(1, sizeof(tmt_config));
  assert(cfg != NULL);
  char err[512] = "";
  static const struct { const char *option; const char *value; bool ok; uint32_t want; } cases[] = {
    {"--timeout", "0", true, 0}, {"--timeout", "030", true, 30}, {"--timeout", "86400", true, 86400},
    {"--timeout", "86401", false, 0}, {"--timeout", "abc", false, 0}, {"--timeout", "", false, 0},
    {"--timeout", "5s", false, 0}, {"--timeout", " 5", false, 0}, {"--timeout", "+5", false, 0}, {"--timeout", "-1", false, 0},
    {"--timeout", "4294967296", false, 0}, {"--timeout", "18446744073709551621", false, 0},
    {"--z3rlimit", "4294967295", true, 4294967295U}, {"--z3rlimit", "4294967296", false, 0}, {"--z3rlimit", "x", false, 0},
    {"-j", "0", true, 1}, {"-j", "3", true, 3}, {"-j", "two", false, 0}, {"--concurrency", "4", true, 4},
    {"--concurrency", "1.5", false, 0},
    {"--shard", "0/1", true, 0}, {"--shard", "2/3", true, 2}, {"--shard", "3/3", false, 0}, {"--shard", "abc/2", false, 0},
    {"--shard", "/2", false, 0}, {"--shard", "0/", false, 0}, {"--shard", "0/2x", false, 0}, {"--shard", "-1/2", false, 0},
    {"--shard", "0/0", false, 0}, {"--shard", "0/4294967298", false, 0}
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char option[32], value[32];
    snprintf(option, sizeof(option), "%s", cases[i].option);
    snprintf(value, sizeof(value), "%s", cases[i].value);
    char *args[] = {"tmfstar", option, value, "a.fst"};
    tmt_config_init(cfg);
    err[0] = '\0';
    if (tmt_config_parse_args(cfg, 4, args, err, sizeof(err)) != cases[i].ok) {
      fprintf(stderr, "unexpected result for %s %s: %s\n", option, value, err);
      assert(false);
    }
    if (!cases[i].ok) {
      assert(strstr(err, "invalid ") != NULL && strstr(err, option) != NULL);
      continue;
    }
    uint32_t got = strcmp(option, "--timeout") == 0 ? cfg->timeout_sec
                 : strcmp(option, "--z3rlimit") == 0 ? cfg->z3rlimit
                 : strcmp(option, "--shard") == 0 ? (uint32_t)cfg->shard_index : cfg->concurrency;
    assert(got == cases[i].want && cfg->timeout_explicit == (strcmp(option, "--timeout") == 0));
  }

  /* One include directory too many is an error, not a silently shorter search path. */
  for (int extra = 0; extra < 2; extra++) {
    char *args[2 * (TMT_MAX_INCLUDES + 1) + 1] = {"tmfstar"};
    int n = 1;
    for (int i = 0; i < TMT_MAX_INCLUDES + extra; i++) {
      args[n++] = i % 2 ? "-I" : "--include";
      args[n++] = "dir";
    }
    tmt_config_init(cfg);
    assert(tmt_config_parse_args(cfg, n, args, err, sizeof(err)) == (extra == 0));
    assert(cfg->include_count == TMT_MAX_INCLUDES && (!extra || strstr(err, "too many") != NULL));
  }
  free(cfg);
  /* Every target is analyzed or the run stops. None is dropped. */
  static char *targets[TMT_MAX_FILES + 2];
  targets[0] = "tmfstar";
  for (int i = 1; i <= TMT_MAX_FILES + 1; i++) targets[i] = "a.fst";
  for (int extra = 0; extra <= 1; extra++) {
    cfg = calloc(1, sizeof(*cfg));
    assert(cfg != NULL);
    char err[256] = "";
    tmt_config_init(cfg);
    assert(tmt_config_parse_args(cfg, TMT_MAX_FILES + 1 + extra, targets, err, sizeof(err)) == (extra == 0));
    assert(cfg->target_count == TMT_MAX_FILES && (!extra || strstr(err, "too many targets") != NULL));
    free(cfg);
  }
  puts("PASS: command line integers, include limit, and target limit");
}

static void test_checkpoint_records(void) {
#define RECORD(fields) "{\"ctx\":\"c\",\"id\":\"tmt-1\"," fields "}\n"
  /* '@' stands for a NUL byte. */
  static const struct { const char *text; size_t loaded; size_t damaged; } cases[] = {
    {"{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1}@garbage", 0, 1},
    {"{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1}@", 0, 1}, {" @" RECORD("\"verdictCode\":1"), 0, 1},
    {RECORD("\"verdictCode\":1,\"detail\":\"a@b\""), 0, 1},
    {RECORD("\"verdictCode\":1"), 1, 0}, {RECORD("\"verdictCode\":8,\"verdict\":\"ignored\""), 1, 0},
    {RECORD("\"verdictCode\":2,\"verdict\":\"spec_gap\",\"witness\":-5,\"durationMs\":1.25,\"proofPassed\":true"), 1, 0},
    {"{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1}", 1, 0}, /* only the newline is missing */
    {"\n  \n", 0, 0}, {"", 0, 0},
    {RECORD("\"verdictCode\":0"), 0, 1}, {RECORD("\"verdictCode\":9"), 0, 1}, {RECORD("\"verdictCode\":257"), 0, 1},
    {RECORD("\"verdictCode\":4294967297"), 0, 1}, {RECORD("\"verdictCode\":-1"), 0, 1}, {RECORD("\"verdictCode\":1.0"), 0, 1},
    {RECORD("\"verdictCode\":\"1\""), 0, 1}, {RECORD("\"verdictCode\":true"), 0, 1}, {RECORD("\"verdictCode\":1x"), 0, 1},
    {RECORD("\"verdictCode\":"), 0, 1}, {RECORD("\"verdict\":\"spec_gap\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"verdict\":\"spec_gap\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"durationMs\":1.2.3"), 0, 1}, {RECORD("\"verdictCode\":1,\"durationMs\":-1"), 0, 1},
    {RECORD("\"verdictCode\":1,\"durationMs\":nan"), 0, 1}, {RECORD("\"verdictCode\":1,\"durationMs\":1."), 0, 1},
    {RECORD("\"verdictCode\":1,\"witness\":9223372036854775808"), 0, 1}, {RECORD("\"verdictCode\":1,\"witness\":1.5"), 0, 1},
    {RECORD("\"verdictCode\":1,\"witness\":-"), 0, 1}, {RECORD("\"verdictCode\":1,\"testRan\":fals"), 0, 1},
    /* Numbers have no leading zero. */
    {RECORD("\"verdictCode\":01"), 0, 1}, {RECORD("\"verdictCode\":1,\"witness\":01"), 0, 1},
    {RECORD("\"verdictCode\":1,\"synthesizedThreshold\":-01"), 0, 1}, {RECORD("\"verdictCode\":1,\"witness\":-00"), 0, 1},
    {RECORD("\"verdictCode\":1,\"durationMs\":00.25"), 0, 1}, {RECORD("\"verdictCode\":1,\"durationMs\":01.5"), 0, 1},
    {RECORD("\"verdictCode\":1,\"durationMs\":.5"), 0, 1}, {RECORD("\"verdictCode\":1,\"extra\":-01"), 0, 1},
    {RECORD("\"verdictCode\":1,\"witness\":0,\"synthesizedThreshold\":-10,\"durationMs\":0.05"), 1, 0},
    {RECORD("\"verdictCode\":1,\"witness\":-0,\"durationMs\":100.00"), 1, 0},
    /* Strings are decoded strictly in every field. */
    {RECORD("\"verdictCode\":1,\"detail\":\"\\u12\""), 0, 1}, {RECORD("\"verdictCode\":1,\"detail\":\"\\q\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"detail\":\"\\uD800\""), 0, 1}, {RECORD("\"verdictCode\":1,\"detail\":\"\xff\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"detail\":7"), 0, 1}, {RECORD("\"verdictCode\":1,\"extra\":\"\\q\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"\\q\":1"), 0, 1}, {RECORD("\"verdictCode\":1,\"extra\":null"), 0, 1},
    /* A repeated key is rejected, however it is spelled. */
    {RECORD("\"verdictCode\":2,\"verdictCode\":1"), 0, 1}, {RECORD("\"verdictCode\":1,\"ctx\":\"c\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"id\":\"tmt-1\""), 0, 1}, {RECORD("\"verdictCode\":1,\"\\u0069d\":\"tmt-1\""), 0, 1},
    {RECORD("\"verdictCode\":1,\"proofPassed\":true,\"proofPassed\":false"), 0, 1},
    {RECORD("\"verdictCode\":1,\"extra\":1,\"extra\":2"), 0, 1}, {RECORD("\"verdictCode\":1,\"\":1,\"\":2"), 0, 1},
    {RECORD("\"verdictCode\":1,\"extra\":1,\"extr\":2,\"xtra\":3,\"\":4"), 1, 0},
    /* The context decides whether a verdict is reused. */
    {"{\"id\":\"tmt-1\",\"verdictCode\":1}\n", 0, 1}, {"{\"ctx\":7,\"id\":\"tmt-1\",\"verdictCode\":1}\n", 0, 1},
    {"{\"ctx\":\"other\",\"id\":\"tmt-1\",\"verdictCode\":1,\"detail\":\"\\\"ctx\\\":\\\"c\\\"\"}\n", 0, 0},
    {RECORD("\"verdictCode\":1,\"proofCtx\":true"), 0, 1},
    {" { \"ctx\" : \"\\u0063\" , \"id\" : \"tmt-1\" , \"verdictCode\" : 1 } \r\n", 1, 0},
    {"{\"ctx\":\"c\",\"verdictCode\":1}\n", 0, 1}, {"{\"ctx\":\"c\",\"id\":\"\",\"verdictCode\":1}\n", 0, 1},
    {"{\"ctx\":\"c\",\"id\":7,\"verdictCode\":1}\n", 0, 1}, {"{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1}} \n", 0, 1},
    {"{\"ctx\":\"other\",\"id\":\"tmt-1\",\"verdictCode\":1}\n", 0, 0}, {"garbage\n", 0, 1}
  };
#undef RECORD
  const char *path = "build/test_checkpoint_records.jsonl";
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char text[512];
    const size_t size = strlen(cases[i].text);
    assert(size < sizeof(text));
    for (size_t k = 0; k < size; k++) text[k] = cases[i].text[k] == '@' ? '\0' : cases[i].text[k];
    assert(tmt_write_file(path, text, size));
    tmt_result_list done = {0};
    size_t mismatched = 0, damaged = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    if (done.count != cases[i].loaded || damaged != cases[i].damaged) {
      fprintf(stderr, "loaded %zu, damaged %zu: %s\n", done.count, damaged, cases[i].text);
      assert(false);
    }
    /* A reset keeps exactly the records that load. */
    done.count = 0;
    assert(tmt_checkpoint_reset_stale(path, "c", NULL));
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == cases[i].loaded && damaged == 0 && mismatched == 0);
    free(done.items);
  }

  /* Each boolean is read by type into its own field, with or without spaces. */
  static const struct { const char *key; size_t offset; } flags[] = {
#define FLAG(k, f) { k, offsetof(tmt_trial_result, f) }
    FLAG("proofPassed", proof_passed), FLAG("testRan", test_ran), FLAG("testFailed", test_failed),
    FLAG("testTimedOut", test_timed_out), FLAG("hasTrace", has_trace), FLAG("reached", reached),
    FLAG("diverged", diverged), FLAG("hasWitness", has_witness), FLAG("graceExited", grace_exited),
    FLAG("graceEscalated", grace_escalated), FLAG("ignoredKillable", ignored_killable)
#undef FLAG
  };
  static const struct { const char *value; int want; } values[] = { /* want -1: damaged */
    {"true", 1}, {" true ", 1}, {"false", 0}, {" false", 0}, {"\"true\"", -1}, {"1", -1}, {"0", -1}, {"True", -1}, {"null", -1}
  };
  const size_t flag_count = sizeof(flags) / sizeof(flags[0]);
  for (size_t f = 0; f < flag_count; f++) {
    for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
      char text[256];
      snprintf(text, sizeof(text), "{\"ctx\": \"c\", \"id\": \"tmt-1\", \"verdictCode\": 2, \"%s\":%s, \"detail\": \"a\\n\\u00e9\"}\n",
               flags[f].key, values[v].value);
      assert(tmt_write_file(path, text, strlen(text)));
      tmt_result_list done = {0};
      size_t mismatched = 0, damaged = 0;
      assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
      assert(done.count == (values[v].want >= 0 ? 1U : 0U) && damaged == (values[v].want < 0 ? 1U : 0U));
      for (size_t g = 0; done.count > 0 && g < flag_count; g++) {
        bool got = false;
        memcpy(&got, (const char *)&done.items[0] + flags[g].offset, sizeof(got));
        assert(got == (g == f && values[v].want == 1));
      }
      assert(done.count == 0 || strcmp(done.items[0].detail, "a\n\xc3\xa9") == 0);
      free(done.items);
    }
  }

  /* The longest detail survives, every proper prefix of a record is damaged, and the next
     record is not joined to a partial line. */
  tmt_trial_result item, next;
  memset(&item, 0, sizeof(item));
  snprintf(item.mutant.finding_id, sizeof(item.mutant.finding_id), "tmt-long");
  item.verdict = 3;
  item.has_witness = true;
  item.witness_val = INT64_MIN;
  item.synthesized_threshold = INT64_MAX;
  item.duration_ms = 12.5;
  memset(item.detail, 1, sizeof(item.detail) - 1);
  next = item;
  snprintf(next.mutant.finding_id, sizeof(next.mutant.finding_id), "tmt-next");
  remove(path);
  assert(tmt_checkpoint_append_ex(path, "c", "p", &item, NULL));
  size_t len = 0;
  char *record = tmt_read_file(path, &len);
  assert(record != NULL && len > 1500);
  size_t body = len; /* without the line end, which is two bytes on Windows */
  while (body > 0 && (record[body - 1] == '\n' || record[body - 1] == '\r')) body--;
  for (size_t cut = 1; cut < len; cut += cut < len - 40 ? 13 : 1) {
    assert(tmt_write_file(path, record, cut));
    assert(tmt_checkpoint_append_ex(path, "c", "p", &next, NULL));
    tmt_result_list done = {0};
    size_t mismatched = 0, damaged = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "p", false, &done, &mismatched, &damaged, NULL));
    const bool whole = cut >= body;
    assert(done.count == (whole ? 2U : 1U) && damaged == (whole ? 0U : 1U) && mismatched == 0);
    const tmt_trial_result *last = &done.items[done.count - 1];
    assert(strcmp(last->mutant.finding_id, "tmt-next") == 0 && last->verdict == 3);
    assert(last->witness_val == INT64_MIN && last->synthesized_threshold == INT64_MAX);
    assert(last->duration_ms == 12.5 && strcmp(last->detail, item.detail) == 0);
    free(done.items);
  }
  free(record);

  /* Tool output cut inside a character, or not UTF-8 at all, does not damage its own record. */
  for (int all = 0; all <= 1; all++) {
    memset(next.detail, all ? 0xff : 'a', sizeof(next.detail) - 1);
    memcpy(next.detail + sizeof(next.detail) - 3, "\xe2\x88", 2);
    remove(path);
    assert(tmt_checkpoint_append_ex(path, "c", "p", &next, NULL));
    tmt_result_list done = {0};
    size_t mismatched = 0, damaged = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "p", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == 1 && damaged == 0);
    assert(all ? strncmp(done.items[0].detail, "\xef\xbf\xbd", 3) == 0 && strlen(done.items[0].detail) == 255
               : strspn(done.items[0].detail, "a") == 253);
    free(done.items);
  }

  /* A string that stops decoding damages only its own record. The first record fills the
     buffers, so using the undecoded rest of a later string would read or write past them. */
  static const char *const broken[] = {
    "\"%s\\q\":1", "\"%s\xff\":1", "\"verdict\":\"%s\\q\"", "\"verdict\":\"%s\xff\"",
    "\"detail\":\"%s\\uD800\"", "\"detail\":\"%s\xc3\"", "\"proofCtx\":\"%s\\u12\"", "\"extra\":\"%s\xff\""
  };
  char longest[3901], prefix[301];
  memset(longest, 'x', sizeof(longest) - 1);
  longest[sizeof(longest) - 1] = '\0';
  memset(prefix, 'y', sizeof(prefix) - 1);
  prefix[sizeof(prefix) - 1] = '\0';
  for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1,\"extra\":\"%s\"}\n", longest);
    fprintf(fp, "{\"ctx\":\"c\",\"id\":\"tmt-2\",\"verdictCode\":1,\"%.250s\":1,", longest);
    fprintf(fp, broken[i], prefix);
    fputs("}\n{\"ctx\":\"c\",\"id\":\"tmt-3\",\"verdictCode\":1}\n", fp);
    fclose(fp);
    tmt_result_list done = {0};
    size_t mismatched = 0, damaged = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == 2 && damaged == 1 && mismatched == 0);
    assert(strcmp(done.items[1].mutant.finding_id, "tmt-3") == 0);
    free(done.items);
  }

  /* An overlong line is one damaged record, whatever its pieces look like. A reset removes it
     as a whole and keeps the record on the next line. */
  static const char whole[] = "{\"ctx\":\"c\",\"id\":\"tmt-1\",\"verdictCode\":1}";
  static const int widths[] = { 1, 4094, 4095, 4096, 5000, 8190, 9000 };
  tmt_result_list done = {0};
  size_t mismatched = 0, damaged = 0;
  for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
    for (int front = 0; front <= 1; front++) {
      FILE *fp = fopen(path, "wb");
      assert(fp != NULL);
      if (front) fputs(whole, fp);
      for (int k = 0; k < widths[i]; k++) fputc('x', fp);
      if (!front) fputs(whole, fp);
      fprintf(fp, "\n%s\n", whole);
      fclose(fp);
      for (int pass = 0; pass <= 1; pass++) {
        done.count = 0;
        assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
        assert(done.count == 1 && damaged == (pass ? 0U : 1U) && mismatched == 0);
        assert(tmt_checkpoint_reset_stale(path, "c", NULL));
      }
    }
  }
  /* A line of exactly the maximum length is read. */
  for (int extra = 0; extra <= 1; extra++) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "%s%*s\n", whole, 4095 + extra - (int)strlen(whole), "");
    fclose(fp);
    done.count = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == (extra ? 0U : 1U) && damaged == (extra ? 1U : 0U));
  }
  /* The line end does not count toward the maximum, and CR LF is one line end. */
  for (int extra = 0; extra <= 1; extra++) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "%s%*s\r\n%s\r\n", whole, 4095 + extra - (int)strlen(whole), "", whole);
    fclose(fp);
    done.count = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == (extra ? 1U : 2U) && damaged == (extra ? 1U : 0U));
  }
  /* A blank line is skipped, but blanks that hide the rest of an overlong line are not. */
  static const struct { int blanks; const char *rest; size_t damaged; } blank_lines[] = {
    {4095, "", 0}, {4095, "\r", 0}, {4094, "x", 1}, {4095, "x", 1}, {4096, "x", 1}, {9000, "x", 1}, {4095, whole, 1}
  };
  for (size_t i = 0; i < sizeof(blank_lines) / sizeof(blank_lines[0]); i++) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "%*s%s\n%s\n", blank_lines[i].blanks, "", blank_lines[i].rest, whole);
    fclose(fp);
    done.count = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == 1 && damaged == blank_lines[i].damaged && mismatched == 0);
  }
  /* Ctrl-Z does not end the file, which it would in a Windows text stream. */
  static const char ctrl_z[] = "{\"ctx\":\"c\",\"id\":\"a\x1a\",\"verdictCode\":1}\r\n\x1a\r\n";
  assert(tmt_write_file(path, ctrl_z, sizeof(ctrl_z) - 1));
  assert(tmt_checkpoint_append_ex(path, "c", "", &item, NULL));
  done.count = 0;
  assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
  assert(done.count == 1 && damaged == 2 && mismatched == 0);
  assert(strcmp(done.items[0].mutant.finding_id, "tmt-long") == 0);

  /* A reset never opens an existing file for its temporary copy, and gives up when no name is free. */
  char taken[64];
  size_t names = 0;
  for (; names < 100; names++) {
    snprintf(taken, sizeof(taken), "%s.%zu.tmp", path, names);
    assert(tmt_write_file(taken, "keep", 4));
    if (names != 1 && names != 99) continue;
    assert(tmt_checkpoint_reset_stale(path, "c", NULL) == (names == 1));
    done.count = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == 1 && damaged == 0);
  }
  while (names-- > 0) {
    snprintf(taken, sizeof(taken), "%s.%zu.tmp", path, names);
    size_t size = 0;
    char *kept = tmt_read_file(taken, &size);
    assert(kept != NULL && size == 4 && memcmp(kept, "keep", 4) == 0);
    free(kept);
    remove(taken);
  }
#ifndef _WIN32
  /* Resetting a checkpoint must never widen its permissions (e.g. 0400/0440 must stay 0400/0440). */
  const mode_t modes[] = { 0400, 0440, 0600 };
  for (size_t mi = 0; mi < sizeof(modes) / sizeof(modes[0]); mi++) {
    assert(chmod(path, modes[mi]) == 0);
    assert(tmt_checkpoint_reset_stale(path, "c", NULL));
    struct stat st_after;
    assert(stat(path, &st_after) == 0);
    assert((st_after.st_mode & 0777) == modes[mi]);
    done.count = 0;
    assert(tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
    assert(done.count == 1 && damaged == 0);
  }
  assert(chmod(path, 0600) == 0);
#endif
  free(done.items);
  done = (tmt_result_list){0};
  remove(path);
  assert(!tmt_checkpoint_load_ex(path, "c", "", false, &done, &mismatched, &damaged, NULL));
  assert(!tmt_checkpoint_reset_stale(path, "c", NULL));
  assert(!tmt_checkpoint_load_ex("build", "c", "", false, &done, &mismatched, &damaged, NULL));
  assert(!tmt_checkpoint_append_ex("build", "c", "", &item, NULL));
  assert(!tmt_checkpoint_append_ex("build/no/such/dir/cp.jsonl", "c", "", &item, NULL));
  puts("PASS: damaged checkpoint records");
}

/* A read error is not the end of the file, even when the limit was reached exactly. */
static void test_read_limit_errors(void) {
  const char *path = "build/test_read_limit.bin";
  assert(tmt_write_file(path, "0123456789", 10));
  for (size_t limit = 9; limit <= 11; limit++) {
    for (int broken = 0; broken <= 1; broken++) {
      FILE *fp = fopen(path, "rb");
      assert(fp != NULL);
      if (broken) fputc('x', fp); /* sets the error indicator of a read-only stream */
      assert((ferror(fp) != 0) == (broken == 1));
      size_t len = 0;
      bool overflow = false;
      char *text = tmt_read_stream_all(fp, limit, &len, &overflow);
      assert((text != NULL) == (!broken && limit >= 10) && overflow == (limit < 10));
      assert(text == NULL || len == 10);
      free(text);
      fclose(fp);
    }
  }
  remove(path);
  puts("PASS: read errors at the size limit");
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <lexer.tsv> <interval.tsv>\n", argv[0]);
    return 1;
  }
  test_strict_config();
  test_undecodable_strings();
  test_exit_gate();
  test_cli_integers();
  test_checkpoint_records();
  test_read_limit_errors();
  test_simd_kernels();
  test_astra_review_regressions();
  test_flip_involution();
  test_c_probe_scanner();
  test_decl_modifiers_and_long_finding_id();
  test_pulsec_dogfood_regressions();
  test_pict_lexer(argv[1]);
  test_pict_interval_verdict(argv[2]);
  test_v030_dogfood_features(argc >= 4 ? argv[3] : "verification/pict/dogfood-features.tsv");
  test_v040_dogfood_fixes(argc >= 5 ? argv[4] : "verification/pict/v040-dogfood.tsv");
  test_v050_dogfood_fixes(argc >= 6 ? argv[5] : "verification/pict/v050-dogfood.tsv");
  test_v060_dogfood_fixes(argc >= 7 ? argv[6] : "verification/pict/v060-dogfood.tsv");
  test_v070_dogfood_fixes(argc >= 8 ? argv[7] : "verification/pict/v070-dogfood.tsv");
  test_v080_dogfood_fixes(argc >= 9 ? argv[8] : "verification/pict/v080-dogfood.tsv");
  test_v090_dogfood_fixes(argc >= 10 ? argv[9] : "verification/pict/v090-dogfood.tsv");
  test_v100_dogfood_fixes(argc >= 11 ? argv[10] : "verification/pict/v100-dogfood.tsv");
  test_v110_dogfood_fixes(argc >= 12 ? argv[11] : "verification/pict/v110-dogfood.tsv");
  test_v120_dogfood_fixes(argc >= 13 ? argv[12] : "verification/pict/v120-dogfood.tsv");
  test_v130_dogfood_fixes(argc >= 14 ? argv[13] : "verification/pict/v130-dogfood.tsv");
  test_v140_dogfood_fixes(argc >= 15 ? argv[14] : "verification/pict/v140-dogfood.tsv");
  test_v141_eta_and_scope_diagnostics(argc >= 16 ? argv[15] : "verification/pict/v141-eta-scope.tsv");
  test_v151_cross_check_fixes(argc >= 17 ? argv[16] : "verification/pict/v151-cross-check.tsv");
  test_spec_gap_killed_by_test(argc >= 18 ? argv[17] : "verification/pict/spec-gap-killed-by-test.tsv");
  puts("ALL CORE UNIT TESTS PASSED");
  return 0;
}
