module TmtPulseTypes

module U8 = FStar.UInt8
module U32 = FStar.UInt32

// Source span with byte offsets [first, last) and 1-based line/column.
type span = {
  first: U32.t;
  last: U32.t;
  line: U32.t;
  col: U32.t
}

// Targeted mutation rules (1..12, enabled in both `--mutators targeted` and `--mutators full`).
let rule_mach_cmp_boundary : U32.t = 1ul
let rule_infix_cmp_boundary : U32.t = 2ul
let rule_equality_negation : U32.t = 3ul
let rule_boolean_op_swap : U32.t = 4ul
let rule_boolean_literal_flip : U32.t = 5ul
let rule_mach_arith_swap : U32.t = 6ul
let rule_int_literal_threshold : U32.t = 7ul
let rule_bitwise_op_swap : U32.t = 8ul
let rule_unary_not_drop : U32.t = 9ul
let rule_option_constructor : U32.t = 10ul
let rule_minmax_swap : U32.t = 11ul
let rule_seq_list_boundary : U32.t = 12ul

// Full-profile conventional mutation rules (13..18, enabled with `--mutators full`).
let rule_cmp_negation : U32.t = 13ul
let rule_mach_arith_alt : U32.t = 14ul
let rule_infix_arith_swap : U32.t = 15ul
let rule_int_literal_zero : U32.t = 16ul
let rule_if_cond_negate : U32.t = 17ul
let rule_boolean_rhs_negate : U32.t = 18ul

// Operator / literal kinds.
let kind_lt : U32.t = 1ul
let kind_le : U32.t = 2ul
let kind_gt : U32.t = 3ul
let kind_ge : U32.t = 4ul
let kind_eq : U32.t = 5ul
let kind_neq : U32.t = 6ul
let kind_and : U32.t = 7ul
let kind_or : U32.t = 8ul
let kind_true : U32.t = 9ul
let kind_false : U32.t = 10ul
let kind_add : U32.t = 11ul
let kind_sub : U32.t = 12ul
let kind_mul : U32.t = 13ul
let kind_div : U32.t = 14ul
let kind_logand : U32.t = 15ul
let kind_logor : U32.t = 16ul
let kind_shl : U32.t = 17ul
let kind_shr : U32.t = 18ul
let kind_threshold_dec : U32.t = 19ul
let kind_threshold_inc : U32.t = 20ul
let kind_rem : U32.t = 21ul
let kind_logxor : U32.t = 22ul
let kind_not : U32.t = 23ul
let kind_id : U32.t = 24ul
let kind_some : U32.t = 25ul
let kind_none_fn : U32.t = 26ul
let kind_min : U32.t = 27ul
let kind_max : U32.t = 28ul
let kind_hd : U32.t = 29ul
let kind_last : U32.t = 30ul
let kind_head : U32.t = 31ul
let kind_tail : U32.t = 32ul
let kind_init : U32.t = 33ul
let kind_lit_zero : U32.t = 34ul
let kind_if_neg : U32.t = 35ul
let kind_and_neg : U32.t = 36ul
let kind_or_neg : U32.t = 37ul

type candidate = {
  rule_id: U32.t;
  orig_kind: U32.t;
  repl_kind: U32.t;
  edit: span;
  ignored: bool
}

let flip_kind (k: U32.t) : U32.t =
  if k = 1ul then 2ul
  else if k = 2ul then 1ul
  else if k = 3ul then 4ul
  else if k = 4ul then 3ul
  else if k = 5ul then 6ul
  else if k = 6ul then 5ul
  else if k = 7ul then 8ul
  else if k = 8ul then 7ul
  else if k = 9ul then 10ul
  else if k = 10ul then 9ul
  else if k = 11ul then 12ul
  else if k = 12ul then 11ul
  else if k = 13ul then 14ul
  else if k = 14ul then 13ul
  else if k = 15ul then 16ul
  else if k = 16ul then 15ul
  else if k = 17ul then 18ul
  else if k = 18ul then 17ul
  else if k = 21ul then 14ul
  else if k = 22ul then 15ul
  else if k = 27ul then 28ul
  else if k = 28ul then 27ul
  else if k = 29ul then 30ul
  else if k = 30ul then 29ul
  else if k = 31ul then 30ul
  else if k = 32ul then 33ul
  else if k = 33ul then 32ul
  else 0ul

// Relational complement: < -> >=, <= -> >, > -> <=, >= -> <.
let negate_cmp_kind (k: U32.t) : U32.t =
  if k = 1ul then 4ul
  else if k = 2ul then 3ul
  else if k = 3ul then 2ul
  else if k = 4ul then 1ul
  else 0ul

// Second arithmetic alternative for --mutators full.
let alt_arith_kind (k: U32.t) : U32.t =
  if k = 11ul then 13ul      // add -> mul
  else if k = 12ul then 14ul // sub -> div
  else if k = 13ul then 11ul // mul -> add
  else if k = 14ul then 21ul // div -> rem
  else if k = 21ul then 11ul // rem -> add
  else 0ul

let flip_kind_involution (k: U32.t)
  : Lemma (requires U32.v k >= 1 /\ U32.v k <= 18)
          (ensures flip_kind (flip_kind k) == k)
  = ()

let negate_cmp_involution (k: U32.t)
  : Lemma (requires U32.v k >= 1 /\ U32.v k <= 4)
          (ensures negate_cmp_kind (negate_cmp_kind k) == k)
  = ()

let make_candidate (rule_id orig_kind repl_kind: U32.t) (edit: span) (ignored: bool) : candidate =
  { rule_id; orig_kind; repl_kind; edit; ignored }

// Verdict codes for dual-layer (F* Proof + Extracted C/Test) analysis.
let verdict_proof_killed : U8.t = 1uy
let verdict_spec_gap : U8.t = 2uy
let verdict_input_gap : U8.t = 3uy
let verdict_assertion_gap : U8.t = 4uy
let verdict_survived : U8.t = 5uy
let verdict_unreached : U8.t = 6uy
let verdict_timeout : U8.t = 7uy
let verdict_ignored : U8.t = 8uy

let classify_verdict
  (ignored: bool)
  (timed_out: bool)
  (proof_passed: bool)
  (test_ran: bool)
  (test_failed: bool)
  (has_trace: bool)
  (reached: bool)
  (diverged: bool)
  (has_witness: bool)
  : U8.t =
  if ignored then verdict_ignored
  else if timed_out then verdict_timeout
  else if not proof_passed then verdict_proof_killed
  else if not test_ran then verdict_spec_gap
  else if test_failed then verdict_spec_gap
  else if has_trace && not reached then verdict_unreached
  else if has_trace && diverged then verdict_assertion_gap
  else if has_trace && has_witness then verdict_input_gap
  else verdict_survived

let classify_proof_killed_sound (test_ran test_failed has_trace reached diverged has_witness: bool)
  : Lemma (ensures classify_verdict false false false test_ran test_failed has_trace reached diverged has_witness == verdict_proof_killed)
  = ()

let classify_spec_gap_on_test_fail (has_trace reached diverged has_witness: bool)
  : Lemma (ensures classify_verdict false false true true true has_trace reached diverged has_witness == verdict_spec_gap)
  = ()

let classify_input_gap_sound ()
  : Lemma (ensures classify_verdict false false true true false true true false true == verdict_input_gap)
  = ()

let classify_assertion_gap_sound (has_witness: bool)
  : Lemma (ensures classify_verdict false false true true false true true true has_witness == verdict_assertion_gap)
  = ()

// Exit code gates shared by the TMT family.
let verdict_is_gap (verdict: U8.t) : bool =
  U8.(verdict >=^ verdict_spec_gap && verdict <=^ verdict_survived)

let verdict_is_gap_exact (verdict: U8.t)
  : Lemma (verdict_is_gap verdict <==>
      (verdict == verdict_spec_gap \/ verdict == verdict_input_gap \/
       verdict == verdict_assertion_gap \/ verdict == verdict_survived))
  = ()

// Whether one finding fails the gap gate. A baseline-suppressed finding never does.
let gap_fails_gate (verdict: U8.t) (suppressed fail_on_gaps fail_on_spec_gaps: bool)
  : Tot (r:bool{r <==> (not suppressed /\
      ((fail_on_gaps /\ verdict_is_gap verdict) \/
       (fail_on_spec_gaps /\ verdict == verdict_spec_gap)))}) =
  not suppressed &&
  ((fail_on_gaps && verdict_is_gap verdict) ||
   (fail_on_spec_gaps && verdict = verdict_spec_gap))

// Precedence: 128+signal > 1 (tool error) > 3 (incomplete) > 2 (gaps) > 0.
let exit_code (signal: U32.t{U32.v signal < 128}) (tool_error incomplete gap_found: bool)
  : Tot (code:U32.t{
      (U32.v signal > 0 ==> U32.v code == 128 + U32.v signal) /\
      (U32.v signal == 0 ==>
        U32.v code <= 3 /\
        (U32.v code == 1 <==> tool_error) /\
        (U32.v code == 3 <==> (not tool_error /\ incomplete)) /\
        (U32.v code == 2 <==> (not tool_error /\ not incomplete /\ gap_found)) /\
        (U32.v code == 0 <==> (not tool_error /\ not incomplete /\ not gap_found)))}) =
  if U32.gt signal 0ul then U32.add 128ul signal
  else if tool_error then 1ul
  else if incomplete then 3ul
  else if gap_found then 2ul
  else 0ul

// ASCII character predicates.
let is_alpha (ch: U8.t) : bool =
  U8.(ch >=^ 65uy && ch <=^ 90uy) || U8.(ch >=^ 97uy && ch <=^ 122uy)

let is_digit (ch: U8.t) : bool =
  U8.(ch >=^ 48uy && ch <=^ 57uy)

let is_hex_digit (ch: U8.t) : bool =
  is_digit ch || U8.(ch >=^ 65uy && ch <=^ 70uy) || U8.(ch >=^ 97uy && ch <=^ 102uy)

let is_ident_start (ch: U8.t) : bool =
  is_alpha ch || ch = 95uy

let is_ident_continue (ch: U8.t) : bool =
  is_alpha ch || is_digit ch || ch = 95uy || ch = 39uy

let is_c_ident_continue (ch: U8.t) : bool =
  is_alpha ch || is_digit ch || ch = 95uy

let is_space (ch: U8.t) : bool =
  ch = 32uy || ch = 9uy || ch = 10uy || ch = 13uy

// The host stores both spellings in 64 bytes including the terminator.
// Keep the original two-byte edit for a single, separated operand.
let boolean_edit_length (span_bytes rhs_bytes: U32.t) (single separated: bool)
  : Tot (n:U32.t{
      (U32.v n == 0 <==>
        (U32.v rhs_bytes == 0 \/ U32.v span_bytes < U32.v rhs_bytes + 2 \/
         (~(single /\ separated) /\ (U32.v span_bytes >= 64 \/ U32.v rhs_bytes + 9 >= 64)))) /\
      (U32.v n > 0 ==> (U32.v n < 64 /\
        (if single && separated then U32.v n == 2
         else U32.v n == U32.v span_bytes /\ U32.v rhs_bytes + 9 < 64)))}) =
  if U32.lt span_bytes 2ul || rhs_bytes = 0ul ||
     U32.gt rhs_bytes (U32.sub span_bytes 2ul) then 0ul
  else if single && separated then 2ul
  else if U32.lt span_bytes 64ul && U32.lte rhs_bytes 54ul then span_bytes
  else 0ul

// The host compares each new endpoint against earlier outputs in this order:
// checkpoint, baseline output, stdout, stderr, baseline lock, baseline input, other inputs.
// Sharing is permitted for combined streams and in-place baseline refresh.
let output_collision (earlier later: U32.t) (same_name same_file: bool)
  : Tot (reject:bool{reject <==>
      ((same_name \/ same_file) /\ U32.v earlier < 5 /\
       ~(U32.v earlier == 2 /\ U32.v later == 3) /\
       ~(U32.v earlier == 1 /\ U32.v later == 5))}) =
  (same_name || same_file) && U32.lt earlier 5ul &&
  not (earlier = 2ul && later = 3ul) &&
  not (earlier = 1ul && later = 5ul)

// Query statistics identify the solver directly. In free-form diagnostics
// require both the solver name and a fatal status on the same line.
let solver_failure (query_killed solver_named fatal_status: bool)
  : Tot (infra:bool{infra <==> (query_killed \/ (solver_named /\ fatal_status))}) =
  query_killed || (solver_named && fatal_status)

// The host supplies the platform's errno values.
let missing_include (code enoent enotdir: U32.t)
  : Tot (skip:bool{skip <==> (code == enoent \/ code == enotdir)}) =
  code = enoent || code = enotdir

// Keep the first error, falling back to the first non-startup diagnostic.
let prefer_diagnostic (have_excerpt have_error startup is_error: bool)
  : Tot (replace:bool{replace <==>
      (~startup /\ ~have_error /\ (~have_excerpt \/ is_error))}) =
  not startup && not have_error && (not have_excerpt || is_error)
