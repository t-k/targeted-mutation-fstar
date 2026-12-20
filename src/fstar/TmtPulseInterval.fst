module TmtPulseInterval

module U32 = FStar.UInt32
module I64 = FStar.Int64
module T = TmtPulseTypes

// Observed runtime extrema for comparisons `lhs <op> K` with constant RHS `K`.
type observation = {
  has_below: bool;
  max_below: I64.t;
  has_eq: bool;
  has_above: bool;
  min_above: I64.t
}

type threshold_plan = {
  has_lower: bool;
  lower_threshold: I64.t;
  lower_witness: I64.t;
  has_upper: bool;
  upper_threshold: I64.t;
  upper_witness: I64.t;
  boundary_flip_diverges: bool
}

// Pure mathematical semantics of relational operators over unbounded integers.
let eval_cmp_spec (op: U32.t) (x: int) (k: int) : bool =
  if op = T.kind_lt then x < k
  else if op = T.kind_le then x <= k
  else if op = T.kind_gt then x > k
  else if op = T.kind_ge then x >= k
  else false

// Observation consistency predicate: every observed value x satisfies this.
let obs_consistent (obs: observation) (k: int) (x: int) : prop =
  (x < k ==> (obs.has_below /\ x <= I64.v obs.max_below)) /\
  (x == k ==> obs.has_eq) /\
  (x > k ==> (obs.has_above /\ I64.v obs.min_above <= x))

// Well-formedness of an observation relative to threshold k.
let obs_wf (obs: observation) (k: int) : prop =
  (obs.has_below ==> I64.v obs.max_below < k) /\
  (obs.has_above ==> I64.v obs.min_above > k)

let min_i64 : I64.t = -9223372036854775807L
let max_i64 : I64.t = 9223372036854775807L

// O(1) verified threshold synthesizer: finds nearest undistinguished threshold on each side
// along with the exact distinguishing witness input.
let synthesize_thresholds (op: U32.t) (k: I64.t) (obs: observation) : threshold_plan =
  let can_dec = I64.gt k min_i64 in
  let can_inc = I64.lt k max_i64 in
  if op = T.kind_lt || op = T.kind_ge then
    let k_minus_1 = if can_dec then I64.sub k 1L else k in
    let k_plus_1 = if can_inc then I64.add k 1L else k in
    let has_lower = can_dec && (if obs.has_below then I64.lt obs.max_below k_minus_1 else true) in
    let has_upper = can_inc && (not obs.has_eq) && (if obs.has_above then I64.gt obs.min_above k else true) in
    {
      has_lower;
      lower_threshold = k_minus_1;
      lower_witness = k_minus_1;
      has_upper;
      upper_threshold = k_plus_1;
      upper_witness = k;
      boundary_flip_diverges = obs.has_eq
    }
  else if op = T.kind_le || op = T.kind_gt then
    let k_minus_1 = if can_dec then I64.sub k 1L else k in
    let k_plus_1 = if can_inc then I64.add k 1L else k in
    let has_lower = can_dec && (not obs.has_eq) && (if obs.has_below then I64.lt obs.max_below k else true) in
    let has_upper = can_inc && (if obs.has_above then I64.gt obs.min_above k_plus_1 else true) in
    {
      has_lower;
      lower_threshold = k_minus_1;
      lower_witness = k;
      has_upper;
      upper_threshold = k_plus_1;
      upper_witness = k_plus_1;
      boundary_flip_diverges = obs.has_eq
    }
  else
    {
      has_lower = false;
      lower_threshold = k;
      lower_witness = k;
      has_upper = false;
      upper_threshold = k;
      upper_witness = k;
      boundary_flip_diverges = false
    }

// Theorem 1: Flipping a comparison boundary (< <-> <=, > <-> >=) diverges at x iff x == k.
let boundary_flip_diverges_iff_eq (op: U32.t) (x: int) (k: int)
  : Lemma (requires U32.v op >= 1 /\ U32.v op <= 4)
          (ensures (eval_cmp_spec op x k <> eval_cmp_spec (T.flip_kind op) x k) <==> x == k)
  = ()

// The host compares whole identifier tokens. Require each branch to name
// exactly one operand, and the two branches to select opposite operands.
let infix_endpoint_flip (c: T.candidate) (then_l then_r else_l else_r: bool)
  : Tot (ok:bool{ok <==>
      (c.rule_id == T.rule_infix_cmp_boundary /\
       U32.v c.orig_kind >= 1 /\ U32.v c.orig_kind <= 4 /\
       c.repl_kind == T.flip_kind c.orig_kind /\
       ((then_l /\ ~then_r /\ ~else_l /\ else_r) \/
        (~then_l /\ then_r /\ else_l /\ ~else_r)))}) =
  c.rule_id = T.rule_infix_cmp_boundary &&
  U32.gte c.orig_kind T.kind_lt && U32.lte c.orig_kind T.kind_ge &&
  c.repl_kind = T.flip_kind c.orig_kind &&
  then_l <> then_r && then_l = else_r && then_r = else_l

// Equal names denote equal values in the pure integer expression. Distinct
// names may also have the same value, in particular at the boundary.
let infix_endpoint_flip_sound (c: T.candidate) (then_l then_r else_l else_r: bool)
  (x y yes no: int)
  : Lemma
      (requires infix_endpoint_flip c then_l then_r else_l else_r /\
                (then_l ==> yes == x) /\ (then_r ==> yes == y) /\
                (else_l ==> no == x) /\ (else_r ==> no == y))
      (ensures (if eval_cmp_spec c.orig_kind x y then yes else no) ==
               (if eval_cmp_spec c.repl_kind x y then yes else no))
  = boundary_flip_diverges_iff_eq c.orig_kind x y

// Theorem 2: Lower synthesized threshold agrees with original on every observed input
// and strictly disagrees on the synthesized witness.
let lower_threshold_sound (op: U32.t) (k: I64.t) (obs: observation) (x: int)
  : Lemma
      (requires
        U32.v op >= 1 /\ U32.v op <= 4 /\
        obs_wf obs (I64.v k) /\
        obs_consistent obs (I64.v k) x /\
        (synthesize_thresholds op k obs).has_lower)
      (ensures
        (let p = synthesize_thresholds op k obs in
         eval_cmp_spec op x (I64.v k) == eval_cmp_spec op x (I64.v p.lower_threshold) /\
         eval_cmp_spec op (I64.v p.lower_witness) (I64.v k) <>
           eval_cmp_spec op (I64.v p.lower_witness) (I64.v p.lower_threshold)))
  = ()

// Theorem 3: Upper synthesized threshold agrees with original on every observed input
// and strictly disagrees on the synthesized witness.
let upper_threshold_sound (op: U32.t) (k: I64.t) (obs: observation) (x: int)
  : Lemma
      (requires
        U32.v op >= 1 /\ U32.v op <= 4 /\
        obs_wf obs (I64.v k) /\
        obs_consistent obs (I64.v k) x /\
        (synthesize_thresholds op k obs).has_upper)
      (ensures
        (let p = synthesize_thresholds op k obs in
         eval_cmp_spec op x (I64.v k) == eval_cmp_spec op x (I64.v p.upper_threshold) /\
         eval_cmp_spec op (I64.v p.upper_witness) (I64.v k) <>
           eval_cmp_spec op (I64.v p.upper_witness) (I64.v p.upper_threshold)))
  = ()
