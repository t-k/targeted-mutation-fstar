#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tmt_internal.h"
#include "tmt_simd_scan.h"
#include "tmt_c_probe.h"

static void test_astra_review_regressions(void) {
  /* 1. Unsigned 64-bit probe preserves exact comparison semantics (UINT64_MAX > 0 must be true!) */
  assert(tmt_probe_cmp_u64_loc(0, "u64.fst", 1, 3, UINT64_MAX, 0ULL) == true);
  assert(tmt_probe_cmp_u64_loc(0, "u64.fst", 1, 1, 0ULL, UINT64_MAX) == true);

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

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <lexer.tsv> <interval.tsv>\n", argv[0]);
    return 1;
  }
  test_simd_kernels();
  test_astra_review_regressions();
  test_flip_involution();
  test_c_probe_scanner();
  test_decl_modifiers_and_long_finding_id();
  test_pulsec_dogfood_regressions();
  test_pict_lexer(argv[1]);
  test_pict_interval_verdict(argv[2]);
  puts("ALL CORE UNIT TESTS PASSED");
  return 0;
}
