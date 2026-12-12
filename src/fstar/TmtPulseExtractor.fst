module TmtPulseExtractor
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module Size = FStar.SizeT
module Seq = FStar.Seq
module T = TmtPulseTypes
module L = TmtPulseLexer

// Helper: check if source[start..stop) equals 2-byte ASCII literal (c0, c1).
fn eq2 (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (c0 c1:U8.t) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 2ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    b0 = c0 && b1 = c1
  } else { false }
}

fn eq3 (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (c0 c1 c2:U8.t) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 3ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    b0 = c0 && b1 = c1 && b2 = c2
  } else { false }
}

fn eq4 (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (c0 c1 c2 c3:U8.t) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 4ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    b0 = c0 && b1 = c1 && b2 = c2 && b3 = c3
  } else { false }
}

fn eq5 (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (c0 c1 c2 c3 c4:U8.t) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 5ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    b0 = c0 && b1 = c1 && b2 = c2 && b3 = c3 && b4 = c4
  } else { false }
}

fn eq6 (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (c0 c1 c2 c3 c4 c5:U8.t) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 6ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    let b5 = L.peek source size (U32.add start 5ul);
    b0 = c0 && b1 = c1 && b2 = c2 && b3 = c3 && b4 = c4 && b5 = c5
  } else { false }
}

// Classify machine-integer module name or alias
// (U8..U64, I8..I64, Size, UInt8..UInt64, Int8..Int64, SizeT).
fn is_mach_int_mod (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let u8 = eq2 source size start stop 85uy 56uy;
  let i8 = eq2 source size start stop 73uy 56uy;
  let u16 = eq3 source size start stop 85uy 49uy 54uy;
  let u32 = eq3 source size start stop 85uy 51uy 50uy;
  let u64 = eq3 source size start stop 85uy 54uy 52uy;
  let i16 = eq3 source size start stop 73uy 49uy 54uy;
  let i32 = eq3 source size start stop 73uy 51uy 50uy;
  let i64 = eq3 source size start stop 73uy 54uy 52uy;
  let sz = eq4 source size start stop 83uy 105uy 122uy 101uy;
  let int8 = eq4 source size start stop 73uy 110uy 116uy 56uy;
  let uint8 = eq5 source size start stop 85uy 73uy 110uy 116uy 56uy;
  let int16 = eq5 source size start stop 73uy 110uy 116uy 49uy 54uy;
  let int32 = eq5 source size start stop 73uy 110uy 116uy 51uy 50uy;
  let int64 = eq5 source size start stop 73uy 110uy 116uy 54uy 52uy;
  let sizet = eq5 source size start stop 83uy 105uy 122uy 101uy 84uy;
  let uint16 = eq6 source size start stop 85uy 73uy 110uy 116uy 49uy 54uy;
  let uint32 = eq6 source size start stop 85uy 73uy 110uy 116uy 51uy 50uy;
  let uint64 = eq6 source size start stop 85uy 73uy 110uy 116uy 54uy 52uy;
  u8 || i8 || u16 || u32 || u64 || i16 || i32 || i64 || sz ||
  int8 || uint8 || int16 || int32 || int64 || sizet || uint16 || uint32 || uint64
}

// Compute non-zero 32-bit FNV-1a hash for identifier slice source[start..stop).
fn hash_ident (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns h:U32.t
  ensures pts_to source #p bytes
{
  let mut i = start;
  let mut acc : U32.t = 2166136261ul;
  while (U32.lt !i stop)
  invariant exists* (cur:U32.t) (hv:U32.t).
    pts_to i cur ** pts_to acc hv ** pts_to source #p bytes **
    pure (U32.v start <= U32.v cur /\ U32.v cur <= U32.v stop)
  decreases (U32.v stop - U32.v !i)
  {
    let cur = !i;
    let b = L.peek source size cur;
    let b32 = FStar.Int.Cast.uint8_to_uint32 b;
    acc := U32.mul_mod (U32.logxor !acc b32) 16777619ul;
    i := U32.add cur 1ul;
  };
  let final_h = !acc;
  if (final_h = 0ul) { 1ul } else { final_h }
}

noeq type alias_table = {
  a0: U32.t; a1: U32.t; a2: U32.t; a3: U32.t;
  a4: U32.t; a5: U32.t; a6: U32.t; a7: U32.t;
  next: U32.t;
  open_mach: bool;
}

inline_for_extraction
let empty_aliases : alias_table = {
  a0 = 0ul; a1 = 0ul; a2 = 0ul; a3 = 0ul;
  a4 = 0ul; a5 = 0ul; a6 = 0ul; a7 = 0ul;
  next = 0ul;
  open_mach = false;
}

inline_for_extraction
let hash_in_table (h:U32.t) (t:alias_table) : bool =
  h <> 0ul &&
  (h = t.a0 || h = t.a1 || h = t.a2 || h = t.a3 ||
   h = t.a4 || h = t.a5 || h = t.a6 || h = t.a7)

inline_for_extraction
let add_alias_to_table (t:alias_table) (h:U32.t) : alias_table =
  if h = 0ul then t
  else if t.next = 0ul then { t with a0 = h; next = 1ul }
  else if t.next = 1ul then { t with a1 = h; next = 2ul }
  else if t.next = 2ul then { t with a2 = h; next = 3ul }
  else if t.next = 3ul then { t with a3 = h; next = 4ul }
  else if t.next = 4ul then { t with a4 = h; next = 5ul }
  else if t.next = 5ul then { t with a5 = h; next = 6ul }
  else if t.next = 6ul then { t with a6 = h; next = 7ul }
  else { t with a7 = h; next = 0ul }

// Scan trailing identifier segment on the current line after `start` (e.g. `FStar.UInt32` -> `UInt32`)
// and return true if it names a machine-integer module or an existing alias.
fn line_ends_with_mach_mod (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size})
  (tbl:alias_table) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let mut pos = start;
  let mut last_s : U32.t = start;
  let mut last_e : U32.t = start;
  let mut seen : bool = false;
  while (
    let cur = !pos;
    if (U32.lt cur size) {
      let c = L.peek source size cur;
      c <> 10uy && c <> 13uy
    } else { false }
  )
  invariant exists* (cur:U32.t) (ls:U32.t) (le:U32.t) (sn:bool).
    pts_to pos cur ** pts_to last_s ls ** pts_to last_e le ** pts_to seen sn **
    pts_to source #p bytes **
    pure (U32.v start <= U32.v cur /\ U32.v cur <= U32.v size /\
          U32.v ls <= U32.v le /\ U32.v le <= U32.v size)
  decreases (U32.v size - U32.v !pos)
  {
    let cur = !pos;
    let c = L.peek source size cur;
    if (c = 32uy || c = 9uy) {
      pos := U32.add cur 1ul;
    } else if (c = 46uy) {
      pos := U32.add cur 1ul;
    } else if (T.is_ident_start c) {
      let stop = L.scan_ident_end source size (U32.add cur 1ul);
      last_s := cur;
      last_e := stop;
      seen := true;
      pos := stop;
    } else {
      // Stop on comment or non-module token
      pos := size;
    }
  };
  if (!seen) {
    let ls = !last_s;
    let le = !last_e;
    let direct = is_mach_int_mod source size ls le;
    if (direct) { true }
    else {
      let h = hash_ident source size ls le;
      hash_in_table h tbl
    }
  } else { false }
}

// Parse `module <Alias> = <TargetPath>` starting right after `module`.
// Returns non-zero hash of `<Alias>` if `<TargetPath>` resolves to a machine-integer module, else 0ul.
fn scan_module_alias_hash (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size})
  (tbl:alias_table) (#p:perm)
  requires pts_to source #p bytes
  returns alias_h:U32.t
  ensures pts_to source #p bytes
{
  let mut pos = start;
  // Skip spaces/tabs
  while (
    let cur = !pos;
    if (U32.lt cur size) {
      let c = L.peek source size cur;
      c = 32uy || c = 9uy
    } else { false }
  )
  invariant exists* (cur:U32.t).
    pts_to pos cur ** pts_to source #p bytes **
    pure (U32.v start <= U32.v cur /\ U32.v cur <= U32.v size)
  decreases (U32.v size - U32.v !pos)
  {
    pos := U32.add !pos 1ul;
  };
  let as_pos = !pos;
  if (U32.lt as_pos size && T.is_ident_start (L.peek source size as_pos)) {
    let ae_pos = L.scan_ident_end source size (U32.add as_pos 1ul);
    pos := ae_pos;
    // Skip spaces/tabs before '='
    while (
      let cur = !pos;
      if (U32.lt cur size) {
        let c = L.peek source size cur;
        c = 32uy || c = 9uy
      } else { false }
    )
    invariant exists* (cur:U32.t).
      pts_to pos cur ** pts_to source #p bytes **
      pure (U32.v ae_pos <= U32.v cur /\ U32.v cur <= U32.v size)
    decreases (U32.v size - U32.v !pos)
    {
      pos := U32.add !pos 1ul;
    };
    let eq_pos = !pos;
    if (U32.lt eq_pos size && L.peek source size eq_pos = 61uy) {
      let rhs_start = U32.add eq_pos 1ul;
      let is_mach = line_ends_with_mach_mod source size rhs_start tbl;
      if (is_mach) {
        hash_ident source size as_pos ae_pos
      } else { 0ul }
    } else { 0ul }
  } else { 0ul }
}

// Helper: check if identifier source[start..stop) is a known or aliased machine-integer module.
fn is_mach_or_alias (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size})
  (tbl:alias_table) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let direct = is_mach_int_mod source size start stop;
  if (direct) { true }
  else {
    let h = hash_ident source size start stop;
    hash_in_table h tbl
  }
}

// Classify comparison-only machine-integer member (`lt`, `lte`, `gt`, `gte`).
fn classify_mach_cmp_only (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns kind:U32.t
  ensures pts_to source #p bytes
{
  if (eq2 source size start stop 108uy 116uy) { T.kind_lt }
  else if (eq3 source size start stop 108uy 116uy 101uy) { T.kind_le }
  else if (eq2 source size start stop 103uy 116uy) { T.kind_gt }
  else if (eq3 source size start stop 103uy 116uy 101uy) { T.kind_ge }
  else { 0ul }
}

// Classify member name after `<MachMod>.`: returns kind_id (0ul if not a mutable operator).
fn classify_mach_op (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns kind:U32.t
  ensures pts_to source #p bytes
{
  if (eq2 source size start stop 108uy 116uy) { T.kind_lt }        // lt
  else if (eq3 source size start stop 108uy 116uy 101uy) { T.kind_le } // lte
  else if (eq2 source size start stop 103uy 116uy) { T.kind_gt }       // gt
  else if (eq3 source size start stop 103uy 116uy 101uy) { T.kind_ge } // gte
  else if (eq3 source size start stop 97uy 100uy 100uy) { T.kind_add } // add
  else if (eq3 source size start stop 115uy 117uy 98uy) { T.kind_sub } // sub
  else if (eq3 source size start stop 109uy 117uy 108uy) { T.kind_mul } // mul
  else if (eq3 source size start stop 100uy 105uy 118uy) { T.kind_div } // div
  else if (eq3 source size start stop 114uy 101uy 109uy) { T.kind_rem } // rem
  else if (eq6 source size start stop 108uy 111uy 103uy 97uy 110uy 100uy) { T.kind_logand } // logand
  else if (eq5 source size start stop 108uy 111uy 103uy 111uy 114uy) { T.kind_logor } // logor
  else if (eq6 source size start stop 108uy 111uy 103uy 120uy 111uy 114uy) { T.kind_logxor } // logxor
  else { 0ul }
}

// Classify `List.` / `Seq.` boundary members (`hd`, `head`, `last`, `tail`, `init`).
fn classify_seq_list_op (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns kind:U32.t
  ensures pts_to source #p bytes
{
  if (eq2 source size start stop 104uy 100uy) { T.kind_hd }
  else if (eq4 source size start stop 104uy 101uy 97uy 100uy) { T.kind_head }
  else if (eq4 source size start stop 108uy 97uy 115uy 116uy) { T.kind_last }
  else if (eq4 source size start stop 116uy 97uy 105uy 108uy) { T.kind_tail }
  else if (eq4 source size start stop 105uy 110uy 105uy 116uy) { T.kind_init }
  else { 0ul }
}

// Check if word is a spec-only keyword (Lemma, GTot, Ghost, prop, slprop).
fn is_spec_keyword (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let k_lemma = eq5 source size start stop 76uy 101uy 109uy 109uy 97uy; // Lemma
  let k_gtot = eq4 source size start stop 71uy 84uy 111uy 116uy;       // GTot
  let k_ghost = eq5 source size start stop 71uy 104uy 111uy 115uy 116uy; // Ghost
  let k_prop = eq4 source size start stop 112uy 114uy 111uy 112uy;     // prop
  let k_slprop = eq6 source size start stop 115uy 108uy 112uy 114uy 111uy 112uy; // slprop
  k_lemma || k_gtot || k_ghost || k_prop || k_slprop
}

// Check if word is a top-level non-executable declaration keyword (type, noeq, val, module, open, assume, unfold).
fn is_non_exec_decl (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let k_type = eq4 source size start stop 116uy 121uy 112uy 101uy;     // type
  let k_noeq = eq4 source size start stop 110uy 111uy 101uy 113uy;     // noeq
  let k_val = eq3 source size start stop 118uy 97uy 108uy;             // val
  let k_mod = eq6 source size start stop 109uy 111uy 100uy 117uy 108uy 101uy; // module
  let k_open = eq4 source size start stop 111uy 112uy 101uy 110uy;     // open
  let k_assume = eq6 source size start stop 97uy 115uy 115uy 117uy 109uy 101uy; // assume
  let k_unfold = eq6 source size start stop 117uy 110uy 102uy 111uy 108uy 100uy; // unfold
  k_type || k_noeq || k_val || k_mod || k_open || k_assume || k_unfold
}

// Check if word is a declaration visibility/extraction modifier (`private`, `noextract`, `inline_for_extraction`).
fn is_decl_modifier (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let len = U32.sub stop start;
  if (len = 7ul) {
    // private
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    let b5 = L.peek source size (U32.add start 5ul);
    let b6 = L.peek source size (U32.add start 6ul);
    b0 = 112uy && b1 = 114uy && b2 = 105uy && b3 = 118uy && b4 = 97uy && b5 = 116uy && b6 = 101uy
  } else if (len = 9ul) {
    // noextract
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    let b5 = L.peek source size (U32.add start 5ul);
    let b6 = L.peek source size (U32.add start 6ul);
    let b7 = L.peek source size (U32.add start 7ul);
    let b8 = L.peek source size (U32.add start 8ul);
    b0 = 110uy && b1 = 111uy && b2 = 101uy && b3 = 120uy && b4 = 116uy &&
    b5 = 114uy && b6 = 97uy && b7 = 99uy && b8 = 116uy
  } else if (len = 21ul) {
    // inline_for_extraction (check prefix `inline_` and suffix `tion`)
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    let b5 = L.peek source size (U32.add start 5ul);
    let b6 = L.peek source size (U32.add start 6ul);
    let b17 = L.peek source size (U32.add start 17ul);
    let b18 = L.peek source size (U32.add start 18ul);
    let b19 = L.peek source size (U32.add start 19ul);
    let b20 = L.peek source size (U32.add start 20ul);
    b0 = 105uy && b1 = 110uy && b2 = 108uy && b3 = 105uy && b4 = 110uy && b5 = 101uy && b6 = 95uy &&
    b17 = 116uy && b18 = 105uy && b19 = 111uy && b20 = 110uy
  } else { false }
}

// Check if word is a Pulse proof statement keyword (`fold`, `unfold`, `rewrite`, `assert`).
fn is_pulse_proof_stmt (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  let k_fold = eq4 source size start stop 102uy 111uy 108uy 100uy; // fold
  let k_unfold = eq6 source size start stop 117uy 110uy 102uy 111uy 108uy 100uy; // unfold
  let k_assert = eq6 source size start stop 97uy 115uy 115uy 101uy 114uy 116uy; // assert
  let len = U32.sub stop start;
  let k_rewrite =
    if (len = 7ul) {
      let b0 = L.peek source size start;
      let b1 = L.peek source size (U32.add start 1ul);
      let b2 = L.peek source size (U32.add start 2ul);
      let b3 = L.peek source size (U32.add start 3ul);
      let b4 = L.peek source size (U32.add start 4ul);
      let b5 = L.peek source size (U32.add start 5ul);
      let b6 = L.peek source size (U32.add start 6ul);
      b0 = 114uy && b1 = 101uy && b2 = 119uy && b3 = 114uy && b4 = 105uy && b5 = 116uy && b6 = 101uy
    } else { false };
  k_fold || k_unfold || k_assert || k_rewrite
}

// Check if word is `invariant` (9) or `decreases` (9).
fn is_while_spec_kw (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size}) (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes
{
  if (U32.sub stop start = 9ul) {
    let b0 = L.peek source size start;
    let b1 = L.peek source size (U32.add start 1ul);
    let b2 = L.peek source size (U32.add start 2ul);
    let b3 = L.peek source size (U32.add start 3ul);
    let b4 = L.peek source size (U32.add start 4ul);
    let b5 = L.peek source size (U32.add start 5ul);
    let b6 = L.peek source size (U32.add start 6ul);
    let b7 = L.peek source size (U32.add start 7ul);
    let b8 = L.peek source size (U32.add start 8ul);
    let is_inv = b0 = 105uy && b1 = 110uy && b2 = 118uy && b3 = 97uy && b4 = 114uy &&
                 b5 = 105uy && b6 = 97uy && b7 = 110uy && b8 = 116uy;
    let is_dec = b0 = 100uy && b1 = 101uy && b2 = 99uy && b3 = 114uy && b4 = 101uy &&
                 b5 = 97uy && b6 = 115uy && b7 = 101uy && b8 = 115uy;
    is_inv || is_dec
  } else { false }
}

// Emit a candidate if `cond` is true and capacity allows.
fn emit_candidate
  (output:array T.candidate) (#cands:FStar.Ghost.erased (Seq.seq T.candidate))
  (capacity:U32.t{U32.v capacity == Seq.length cands})
  (count_ref:ref U32.t) (#cur_count:FStar.Ghost.erased U32.t)
  (cond:bool)
  (cand:T.candidate)
  requires pts_to output cands ** pts_to count_ref cur_count ** pure (U32.v cur_count <= U32.v capacity)
  returns _:unit
  ensures exists* (cands':Seq.seq T.candidate) (n':U32.t).
    pts_to output cands' ** pts_to count_ref n' **
    pure (Seq.length cands' == U32.v capacity /\ U32.v n' <= U32.v capacity)
{
  pts_to_len output;
  let n = !count_ref;
  if (cond && U32.lt n capacity) {
    output.(Size.uint32_to_sizet n) <- cand;
    count_ref := U32.add n 1ul;
  }
}

// Mark all already-emitted candidates on `target_line` as ignored (handles same-line `// tmt:ignore`).
fn mark_line_ignored
  (output:array T.candidate) (#cands:FStar.Ghost.erased (Seq.seq T.candidate))
  (capacity:U32.t{U32.v capacity == Seq.length cands})
  (count:U32.t{U32.v count <= U32.v capacity})
  (target_line:U32.t)
  requires pts_to output cands
  returns marked_any:bool
  ensures exists* (cands':Seq.seq T.candidate).
    pts_to output cands' ** pure (Seq.length cands' == U32.v capacity)
{
  pts_to_len output;
  let mut idx = count;
  let mut any = false;
  while (
    let i = !idx;
    U32.gt i 0ul
  )
  invariant exists* (i:U32.t) (a:bool) (cs:Seq.seq T.candidate).
    pts_to idx i ** pts_to any a ** pts_to output cs ** pure (
      U32.v i <= U32.v count /\ Seq.length cs == U32.v capacity)
  decreases (U32.v !idx)
  {
    let i = U32.sub !idx 1ul;
    let c = output.(Size.uint32_to_sizet i);
    if (c.edit.line = target_line) {
      output.(Size.uint32_to_sizet i) <- { c with ignored = true };
      any := true;
      idx := i;
    } else {
      idx := 0ul;
    }
  };
  !any
}

// Region state constants:
// 0 = TOP, 1 = SPEC_DECL, 2 = LET_SIG, 3 = FN_HEADER, 4 = EXEC_LET, 5 = EXEC_FN, 6 = WHILE_SPEC

// Verified single-pass F*/Pulse mutation candidate extractor.
// Guarantees memory safety, termination, and `count <= capacity`.
fn extract_fst
  (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes /\ U32.v size <= 16777216})
  (output:array T.candidate) (#cands:FStar.Ghost.erased (Seq.seq T.candidate))
  (capacity:U32.t{U32.v capacity == Seq.length cands})
  (include_specs:bool)
  (full_mode:bool)
  (#p:perm)
  requires pts_to source #p bytes ** pts_to output cands
  returns count:U32.t
  ensures exists* (cands':Seq.seq T.candidate).
    pts_to source #p bytes ** pts_to output cands' **
    pure (Seq.length cands' == U32.v capacity /\ U32.v count <= U32.v capacity)
{
  let mut cursor : U32.t = 0ul;
  let mut line : U32.t = 1ul;
  let mut line_start : U32.t = 0ul;
  let mut count_ref : U32.t = 0ul;
  let mut region : U8.t = 0uy;
  let mut paren_depth : U32.t = 0ul;
  let mut brace_depth : U32.t = 0ul;
  let mut expect_bind_eq : bool = false;
  let mut at_decl_head : bool = false;
  let mut ignore_line : U32.t = 0ul;
  let mut aliases : alias_table = empty_aliases;

  while (U32.lt !cursor size)
  invariant exists* (at:U32.t) (ln:U32.t) (ls:U32.t) (cnt:U32.t) (reg:U8.t)
                    (pd:U32.t) (bd:U32.t) (eb:bool) (dh:bool) (igl:U32.t)
                    (tbl:alias_table) (cs:Seq.seq T.candidate).
    pts_to cursor at ** pts_to line ln ** pts_to line_start ls **
    pts_to count_ref cnt ** pts_to region reg **
    pts_to paren_depth pd ** pts_to brace_depth bd **
    pts_to expect_bind_eq eb ** pts_to at_decl_head dh ** pts_to ignore_line igl **
    pts_to aliases tbl **
    pts_to source #p bytes ** pts_to output cs **
    pure (U32.v at <= U32.v size /\ U32.v ls <= U32.v at /\
          U32.v ln <= U32.v at + 1 /\
          U32.v cnt <= U32.v capacity /\ Seq.length cs == U32.v capacity)
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let c0 = L.peek source size at;
    let next1 = U32.add at 1ul;
    let c1 = L.peek source size next1;
    let ln = !line;
    let ls = !line_start;
    let col = U32.add (U32.sub at ls) 1ul;
    let reg = !region;
    let in_exec = include_specs || reg = 4uy || reg = 5uy;
    let is_ign = (!ignore_line = ln);

    if (c0 = 10uy) {
      // Newline
      line := U32.add ln 1ul;
      line_start := next1;
      cursor := next1;
    } else if (c0 = 32uy || c0 = 9uy || c0 = 13uy) {
      cursor := next1;
    } else if (c0 = 47uy && c1 = 47uy && U32.lt next1 size) {
      // Line comment `// ...`
      let stop = L.skip_line_comment source size (U32.add at 2ul);
      let has_ign = L.contains_tmt_ignore source size at stop;
      if (has_ign) {
        let marked = mark_line_ignored output capacity !count_ref ln;
        if (not marked) { ignore_line := U32.add ln 1ul; };
      };
      cursor := stop;
    } else if (c0 = 40uy && c1 = 42uy && U32.lt next1 size) {
      // Nested block comment `(* ... *)`
      let stop = L.skip_nested_block_comment source size (U32.add at 2ul);
      let has_ign = L.contains_tmt_ignore source size at stop;
      if (has_ign) {
        let marked = mark_line_ignored output capacity !count_ref ln;
        if (not marked) { ignore_line := U32.add ln 1ul; };
      };
      // Update line count inside block comment
      let mut scan = at;
      while (U32.lt !scan stop)
      invariant exists* (sc:U32.t) (l2:U32.t) (ls2:U32.t).
        pts_to scan sc ** pts_to line l2 ** pts_to line_start ls2 ** pts_to source #p bytes **
        pure (U32.v at <= U32.v sc /\ U32.v sc <= U32.v stop /\
              U32.v ls2 <= U32.v sc /\ U32.v l2 <= U32.v sc + 1)
      decreases (U32.v stop - U32.v !scan)
      {
        let s = !scan;
        let b = L.peek source size s;
        if (b = 10uy) {
          line := U32.add !line 1ul;
          line_start := U32.add s 1ul;
        };
        scan := U32.add s 1ul;
      };
      cursor := stop;
    } else if (c0 = 34uy) {
      // String literal `"..."` — also track embedded newlines so line/col stay exact!
      let stop = L.skip_string_literal source size next1;
      let mut scan = at;
      while (U32.lt !scan stop)
      invariant exists* (sc:U32.t) (l2:U32.t) (ls2:U32.t).
        pts_to scan sc ** pts_to line l2 ** pts_to line_start ls2 ** pts_to source #p bytes **
        pure (U32.v at <= U32.v sc /\ U32.v sc <= U32.v stop /\
              U32.v ls2 <= U32.v sc /\ U32.v l2 <= U32.v sc + 1)
      decreases (U32.v stop - U32.v !scan)
      {
        let s = !scan;
        let b = L.peek source size s;
        if (b = 10uy) {
          line := U32.add !line 1ul;
          line_start := U32.add s 1ul;
        };
        scan := U32.add s 1ul;
      };
      cursor := stop;
    } else if (c0 = 39uy) {
      // Character literal `'x'` vs F* type variable `'a`
      let stop = L.try_skip_char_literal source size at;
      if (U32.gt stop at) { cursor := stop; }
      else { cursor := next1; }
    } else if (c0 = 40uy) {
      // '('
      let pd = !paren_depth;
      if (U32.lt pd 1000000ul) { paren_depth := U32.add pd 1ul; };
      cursor := next1;
    } else if (c0 = 41uy) {
      // ')'
      let pd = !paren_depth;
      if (U32.gt pd 0ul) { paren_depth := U32.sub pd 1ul; };
      cursor := next1;
    } else if (c0 = 123uy) {
      // '{'
      let bd = !brace_depth;
      if (reg = 3uy && !paren_depth = 0ul) {
        // Opening `{` of Pulse `fn` body!
        region := 5uy;
        brace_depth := 1ul;
      } else if (reg = 6uy) {
        // Opening `{` of Pulse `while` loop body after `invariant`/`decreases`!
        region := 5uy;
        if (U32.lt bd 1000000ul) { brace_depth := U32.add bd 1ul; };
      } else {
        if (U32.lt bd 1000000ul) { brace_depth := U32.add bd 1ul; };
      };
      cursor := next1;
    } else if (c0 = 125uy) {
      // '}'
      let bd = !brace_depth;
      if (U32.gt bd 0ul) {
        let nb = U32.sub bd 1ul;
        brace_depth := nb;
        if ((reg = 5uy || reg = 7uy) && nb = 0ul) {
          region := 0uy;
        };
      };
      cursor := next1;
    } else if (c0 = 59uy && reg = 7uy && !paren_depth = 0ul) {
      // ';' ends a Pulse proof statement (`fold ...;`, `rewrite ...;`, `assert ...;`)
      region := 5uy;
      cursor := next1;
    } else if (T.is_ident_start c0) {
      let stop = L.scan_ident_end source size next1;
      let is_let = eq3 source size at stop 108uy 101uy 116uy; // let
      let is_fn = eq2 source size at stop 102uy 110uy;       // fn
      let is_ghost_kw = eq5 source size at stop 103uy 104uy 111uy 115uy 116uy; // ghost
      let is_mod = is_decl_modifier source size at stop;
      let is_non_exec = is_non_exec_decl source size at stop;
      let is_spec = is_spec_keyword source size at stop;
      let is_wspec = is_while_spec_kw source size at stop;
      let is_pproof = is_pulse_proof_stmt source size at stop;
      let is_top_head = (col = 1ul) || !at_decl_head;

      if (is_top_head && is_mod) {
        region := 0uy;
        paren_depth := 0ul;
        brace_depth := 0ul;
        expect_bind_eq := false;
        at_decl_head := true;
        cursor := stop;
      } else if (is_top_head && is_ghost_kw) {
        region := 1uy; // SPEC_DECL (e.g. `ghost fn`)
        paren_depth := 0ul;
        brace_depth := 0ul;
        expect_bind_eq := false;
        at_decl_head := false;
        cursor := stop;
      } else if (is_top_head && is_let) {
        region := 2uy; // LET_SIG
        paren_depth := 0ul;
        brace_depth := 0ul;
        expect_bind_eq := false;
        at_decl_head := false;
        cursor := stop;
      } else if (is_top_head && is_fn) {
        region := 3uy; // FN_HEADER
        paren_depth := 0ul;
        brace_depth := 0ul;
        expect_bind_eq := false;
        at_decl_head := false;
        cursor := stop;
      } else if (is_top_head && is_non_exec) {
        region := 1uy; // SPEC_DECL (`module X = Y`, `open FStar.UInt32`, `type t = ...`, etc.)
        paren_depth := 0ul;
        brace_depth := 0ul;
        expect_bind_eq := true;
        at_decl_head := false;
        let is_open_kw = eq4 source size at stop 111uy 112uy 101uy 110uy;
        let is_module_kw = eq6 source size at stop 109uy 111uy 100uy 117uy 108uy 101uy;
        let cur_tbl = !aliases;
        if (is_open_kw) {
          let opens_mach = line_ends_with_mach_mod source size stop cur_tbl;
          if (opens_mach) { aliases := { cur_tbl with open_mach = true }; };
        } else if (is_module_kw) {
          let ah = scan_module_alias_hash source size stop cur_tbl;
          if (ah <> 0ul) { aliases := add_alias_to_table cur_tbl ah; };
        };
        cursor := stop;
      } else if (reg = 2uy && !paren_depth = 0ul && is_spec) {
        // Only treat `Lemma`/`prop`/`slprop`/`Ghost`/`GTot` outside `( ... )` parameter lists as spec-only!
        // This preserves Pulse `let rec f (input:tape) (#frame:slprop) : Tot (stt ...) = ...`.
        region := 1uy;
        at_decl_head := false;
        cursor := stop;
      } else if (reg = 5uy && is_wspec) {
        // `invariant` or `decreases` inside Pulse fn
        region := 6uy;
        at_decl_head := false;
        cursor := stop;
      } else if (reg = 5uy && is_pproof) {
        // Pulse proof statement (`fold`, `unfold`, `rewrite`, `assert`) inside fn body
        region := 7uy;
        at_decl_head := false;
        cursor := stop;
      } else if (in_exec && is_let) {
        // Local `let x = ...` or `let mut x = ...`
        expect_bind_eq := true;
        at_decl_head := false;
        cursor := stop;
      } else if (in_exec && eq4 source size at stop 116uy 114uy 117uy 101uy) {
        // `true` -> `false`
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_boolean_literal_flip T.kind_true T.kind_false sp is_ign);
        cursor := stop;
      } else if (in_exec && eq5 source size at stop 102uy 97uy 108uy 115uy 101uy) {
        // `false` -> `true`
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_boolean_literal_flip T.kind_false T.kind_true sp is_ign);
        cursor := stop;
      } else if (in_exec && eq3 source size at stop 110uy 111uy 116uy &&
                 U32.lt stop size && (L.peek source size stop = 32uy || L.peek source size stop = 40uy)) {
        // `not` -> `id` (unary-not-drop/v1)
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_unary_not_drop T.kind_not T.kind_id sp is_ign);
        cursor := stop;
      } else if (in_exec && eq4 source size at stop 83uy 111uy 109uy 101uy &&
                 U32.lt stop size && (L.peek source size stop = 32uy || L.peek source size stop = 40uy)) {
        // `Some` -> `(fun _ -> None)` (option-constructor/v1)
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_option_constructor T.kind_some T.kind_none_fn sp is_ign);
        cursor := stop;
      } else if (in_exec && eq3 source size at stop 109uy 105uy 110uy &&
                 U32.lt stop size && L.peek source size stop = 32uy) {
        // `min` -> `max` (minmax-swap/v1)
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_minmax_swap T.kind_min T.kind_max sp is_ign);
        cursor := stop;
      } else if (in_exec && eq3 source size at stop 109uy 97uy 120uy &&
                 U32.lt stop size && L.peek source size stop = 32uy) {
        // `max` -> `min` (minmax-swap/v1)
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_minmax_swap T.kind_max T.kind_min sp is_ign);
        cursor := stop;
      } else if (in_exec && full_mode && eq2 source size at stop 105uy 102uy &&
                 U32.lt stop size && U32.lt (U32.add stop 1ul) size &&
                 L.peek source size stop = 32uy && L.peek source size (U32.add stop 1ul) = 40uy) {
        // Full mode: `if (` -> `if not (` (if-cond-negate/v1)
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_if_cond_negate T.kind_if_neg T.kind_if_neg sp is_ign);
        cursor := stop;
      } else if (in_exec && (eq4 source size at stop 76uy 105uy 115uy 116uy || eq3 source size at stop 83uy 101uy 113uy) &&
                 U32.lt stop size && L.peek source size stop = 46uy) {
        // `List.hd`/`last`, `Seq.head`/`last`/`tail`/`init` (seq-list-boundary/v1)
        let member_start = U32.add stop 1ul;
        if (U32.lt member_start size && T.is_ident_start (L.peek source size member_start)) {
          let member_stop = L.scan_ident_end source size (U32.add member_start 1ul);
          let kind = classify_seq_list_op source size member_start member_stop;
          let mcol = U32.add (U32.sub member_start ls) 1ul;
          let sp : T.span = { first = member_start; last = member_stop; line = ln; col = mcol };
          emit_candidate output capacity count_ref (U32.gt kind 0ul)
            (T.make_candidate T.rule_seq_list_boundary kind (T.flip_kind kind) sp is_ign);
          cursor := member_stop;
        } else {
          cursor := stop;
        }
      } else if (in_exec &&
                 U32.lt stop size && L.peek source size stop = 46uy &&
                 is_mach_or_alias source size at stop !aliases) {
        // Qualified machine-int operator e.g. `U32.lt`, `FStar.UInt32.gte`, `Money.gte`, `Size.lte`
        let member_start = U32.add stop 1ul;
        if (U32.lt member_start size && T.is_ident_start (L.peek source size member_start)) {
          let member_stop = L.scan_ident_end source size (U32.add member_start 1ul);
          let kind = classify_mach_op source size member_start member_stop;
          let rule =
            if (U32.lte kind 4ul) { T.rule_mach_cmp_boundary }
            else if (U32.lte kind 14ul || kind = T.kind_rem) { T.rule_mach_arith_swap }
            else { T.rule_bitwise_op_swap };
          let mcol = U32.add (U32.sub member_start ls) 1ul;
          let sp : T.span = { first = member_start; last = member_stop; line = ln; col = mcol };
          emit_candidate output capacity count_ref (U32.gt kind 0ul)
            (T.make_candidate rule kind (T.flip_kind kind) sp is_ign);
          // Full mode extras: relational complement (rule 13) and 2nd arithmetic alternative (rule 14)
          emit_candidate output capacity count_ref (full_mode && U32.gt kind 0ul && U32.lte kind 4ul)
            (T.make_candidate T.rule_cmp_negation kind (T.negate_cmp_kind kind) sp is_ign);
          let alt_k = T.alt_arith_kind kind;
          emit_candidate output capacity count_ref (full_mode && U32.gt alt_k 0ul)
            (T.make_candidate T.rule_mach_arith_alt kind alt_k sp is_ign);
          cursor := member_stop;
        } else {
          cursor := stop;
        }
      } else if (in_exec && (!aliases).open_mach &&
                 U32.lt stop size && (L.peek source size stop = 32uy || L.peek source size stop = 40uy)) {
        // Unqualified machine-int comparison after `open FStar.UInt32` (e.g. `gte amount 5000ul`)
        let not_after_dot =
          if (U32.gt at 0ul) { L.peek source size (U32.sub at 1ul) <> 46uy }
          else { true };
        let kind = classify_mach_cmp_only source size at stop;
        let sp : T.span = { first = at; last = stop; line = ln; col = col };
        emit_candidate output capacity count_ref (not_after_dot && U32.gt kind 0ul)
          (T.make_candidate T.rule_mach_cmp_boundary kind (T.flip_kind kind) sp is_ign);
        emit_candidate output capacity count_ref (not_after_dot && full_mode && U32.gt kind 0ul)
          (T.make_candidate T.rule_cmp_negation kind (T.negate_cmp_kind kind) sp is_ign);
        cursor := stop;
      } else {
        cursor := stop;
      }
    } else if (in_exec && T.is_digit c0) {
      // Full mode also covers decimal nat/int literals in expressions and patterns.
      let stop = L.scan_int_literal_end source size next1;
      let last_ch = L.peek source size (U32.sub stop 1ul);
      let is_typed_lit =
        U32.gt stop next1 &&
        (last_ch = 108uy || last_ch = 121uy || last_ch = 115uy || last_ch = 76uy || last_ch = 122uy);
      let following = L.peek source size stop;
      let previous = if (U32.gt at 0ul) { L.peek source size (U32.sub at 1ul) } else { 0uy };
      let decimal = full_mode && previous <> 46uy &&
                    following <> 46uy && not (T.is_ident_continue following);
      let eligible = is_typed_lit || decimal;
      let sp : T.span = { first = at; last = stop; line = ln; col = col };
      emit_candidate output capacity count_ref eligible
        (T.make_candidate T.rule_int_literal_threshold T.kind_threshold_dec T.kind_threshold_dec sp is_ign);
      emit_candidate output capacity count_ref eligible
        (T.make_candidate T.rule_int_literal_threshold T.kind_threshold_inc T.kind_threshold_inc sp is_ign);
      emit_candidate output capacity count_ref (full_mode && eligible)
        (T.make_candidate T.rule_int_literal_zero T.kind_lit_zero T.kind_lit_zero sp is_ign);
      cursor := stop;
    } else if (c0 = 61uy) {
      // '='
      if (c1 = 61uy && U32.lt next1 size) {
        // '==' (propositional equality, skip)
        cursor := U32.add at 2ul;
      } else if (c1 = 62uy && U32.lt next1 size) {
        // '=>'
        cursor := U32.add at 2ul;
      } else if (reg = 2uy && !paren_depth = 0ul && !brace_depth = 0ul) {
        // Top-level `let f ... =` transitions to EXEC_LET!
        region := 4uy;
        cursor := next1;
      } else if (!expect_bind_eq) {
        expect_bind_eq := false;
        cursor := next1;
      } else if (in_exec && !brace_depth = 0ul) {
        // Equality comparison `a = b` (or `=^`)
        let op_end = if (c1 = 94uy && U32.lt next1 size) { U32.add at 2ul } else { next1 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_equality_negation T.kind_eq T.kind_neq sp is_ign);
        cursor := op_end;
      } else if (in_exec && reg = 5uy) {
        // Inside Pulse fn body `{ ... }`: `=` is equality comparison (assignments use `:=`)
        let op_end = if (c1 = 94uy && U32.lt next1 size) { U32.add at 2ul } else { next1 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_equality_negation T.kind_eq T.kind_neq sp is_ign);
        cursor := op_end;
      } else {
        cursor := next1;
      }
    } else if (c0 = 58uy && c1 = 61uy && U32.lt next1 size) {
      // ':=' Pulse assignment (not equality)
      cursor := U32.add at 2ul;
    } else if (c0 = 45uy && c1 = 62uy && U32.lt next1 size) {
      // '->' arrow (not '>')
      cursor := U32.add at 2ul;
    } else if (c0 = 60uy && c1 = 45uy && U32.lt next1 size) {
      // '<-' array write (not '<')
      cursor := U32.add at 2ul;
    } else if (in_exec && c0 = 60uy) {
      // '<', '<=', '<>', '<^', '<=^', '<>^'
      if (c1 = 62uy && U32.lt next1 size) {
        let next2 = U32.add at 2ul;
        let op_end = if (U32.lt next2 size && L.peek source size next2 = 94uy) { U32.add at 3ul } else { next2 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_equality_negation T.kind_neq T.kind_eq sp is_ign);
        cursor := op_end;
      } else if (c1 = 61uy && U32.lt next1 size) {
        let next2 = U32.add at 2ul;
        let c2 = L.peek source size next2;
        if (c2 = 61uy && U32.lt next2 size) {
          // '<==' skip
          cursor := U32.add at 3ul;
        } else {
          let op_end = if (c2 = 94uy && U32.lt next2 size) { U32.add at 3ul } else { next2 };
          let sp : T.span = { first = at; last = op_end; line = ln; col = col };
          emit_candidate output capacity count_ref true
            (T.make_candidate T.rule_infix_cmp_boundary T.kind_le T.kind_lt sp is_ign);
          emit_candidate output capacity count_ref full_mode
            (T.make_candidate T.rule_cmp_negation T.kind_le T.kind_gt sp is_ign);
          cursor := op_end;
        }
      } else {
        let op_end = if (c1 = 94uy && U32.lt next1 size) { U32.add at 2ul } else { next1 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_infix_cmp_boundary T.kind_lt T.kind_le sp is_ign);
        emit_candidate output capacity count_ref full_mode
          (T.make_candidate T.rule_cmp_negation T.kind_lt T.kind_ge sp is_ign);
        cursor := op_end;
      }
    } else if (in_exec && c0 = 62uy) {
      // '>', '>=', '>^', '>=^'
      if (c1 = 61uy && U32.lt next1 size) {
        let next2 = U32.add at 2ul;
        let op_end = if (U32.lt next2 size && L.peek source size next2 = 94uy) { U32.add at 3ul } else { next2 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_infix_cmp_boundary T.kind_ge T.kind_gt sp is_ign);
        emit_candidate output capacity count_ref full_mode
          (T.make_candidate T.rule_cmp_negation T.kind_ge T.kind_lt sp is_ign);
        cursor := op_end;
      } else {
        let op_end = if (c1 = 94uy && U32.lt next1 size) { U32.add at 2ul } else { next1 };
        let sp : T.span = { first = at; last = op_end; line = ln; col = col };
        emit_candidate output capacity count_ref true
          (T.make_candidate T.rule_infix_cmp_boundary T.kind_gt T.kind_ge sp is_ign);
        emit_candidate output capacity count_ref full_mode
          (T.make_candidate T.rule_cmp_negation T.kind_gt T.kind_le sp is_ign);
        cursor := op_end;
      }
    } else if (in_exec && full_mode && (c0 = 43uy || c0 = 45uy || c0 = 42uy || c0 = 47uy) &&
               U32.gt at 0ul && U32.lt next1 size && c1 = 32uy) {
      // Full mode: spaced infix arithmetic `+` <-> `-`, `*` <-> `/`
      let prev_ch = L.peek source size (U32.sub at 1ul);
      let kind =
        if (c0 = 43uy) { T.kind_add }
        else if (c0 = 45uy) { T.kind_sub }
        else if (c0 = 42uy) { T.kind_mul }
        else { T.kind_div };
      let sp : T.span = { first = at; last = next1; line = ln; col = col };
      emit_candidate output capacity count_ref (prev_ch = 32uy)
        (T.make_candidate T.rule_infix_arith_swap kind (T.flip_kind kind) sp is_ign);
      cursor := next1;
    } else if (in_exec && c0 = 38uy && c1 = 38uy && U32.lt next1 size) {
      // '&&' -> '||' (+ '&& not' in full mode)
      let op_end = U32.add at 2ul;
      let sp : T.span = { first = at; last = op_end; line = ln; col = col };
      emit_candidate output capacity count_ref true
        (T.make_candidate T.rule_boolean_op_swap T.kind_and T.kind_or sp is_ign);
      emit_candidate output capacity count_ref full_mode
        (T.make_candidate T.rule_boolean_rhs_negate T.kind_and T.kind_and_neg sp is_ign);
      cursor := op_end;
    } else if (in_exec && c0 = 124uy && c1 = 124uy && U32.lt next1 size) {
      // '||' -> '&&' (+ '|| not' in full mode)
      let op_end = U32.add at 2ul;
      let sp : T.span = { first = at; last = op_end; line = ln; col = col };
      emit_candidate output capacity count_ref true
        (T.make_candidate T.rule_boolean_op_swap T.kind_or T.kind_and sp is_ign);
      emit_candidate output capacity count_ref full_mode
        (T.make_candidate T.rule_boolean_rhs_negate T.kind_or T.kind_or_neg sp is_ign);
      cursor := op_end;
    } else {
      cursor := next1;
    }
  };
  !count_ref
}
