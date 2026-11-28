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

// Mutation rule IDs.
let rule_mach_cmp_boundary : U32.t = 1ul
let rule_infix_cmp_boundary : U32.t = 2ul
let rule_equality_negation : U32.t = 3ul
let rule_boolean_op_swap : U32.t = 4ul
let rule_boolean_literal_flip : U32.t = 5ul
let rule_mach_arith_swap : U32.t = 6ul
let rule_int_literal_threshold : U32.t = 7ul
let rule_bitwise_op_swap : U32.t = 8ul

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
  else 0ul

let flip_kind_involution (k: U32.t)
  : Lemma (requires U32.v k >= 1 /\ U32.v k <= 18)
          (ensures flip_kind (flip_kind k) == k)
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
