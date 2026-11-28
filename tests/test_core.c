#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tmt_internal.h"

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
  uint32_t n = TmtPulseExtractor_extract_fst((uint8_t *)src, (uint32_t)strlen(src), out, 64, false);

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

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <lexer.tsv> <interval.tsv>\n", argv[0]);
    return 1;
  }
  test_flip_involution();
  test_c_probe_scanner();
  test_pict_lexer(argv[1]);
  test_pict_interval_verdict(argv[2]);
  puts("ALL CORE UNIT TESTS PASSED");
  return 0;
}
