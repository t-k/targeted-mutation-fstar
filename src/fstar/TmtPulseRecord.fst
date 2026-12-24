module TmtPulseRecord
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module Seq = FStar.Seq
module T = TmtPulseTypes
module L = TmtPulseLexer
open TmtPulseConfig

// Checkpoint records: one flat object per line whose values are strings, numbers, or booleans.
let record_step (state kind: U8.t) : U8.t =
  if state = st_value then (if is_scalar kind || kind = tok_other then st_after_value else st_error)
  else grammar_step state kind

let rec record_members (ts: list U8.t) : Tot bool (decreases ts) =
  match ts with
  | k :: c :: v :: d :: rest ->
    k = tok_string && c = tok_colon && (is_scalar v || v = tok_other) &&
    (if d = tok_rbrace then rest = [tok_end] else d = tok_comma && record_members rest)
  | _ -> false

let is_record (ts: list U8.t) : bool =
  match ts with
  | o :: rest -> o = tok_lbrace && (rest = [tok_rbrace; tok_end] || record_members rest)
  | [] -> false

let rec run_record (state: U8.t) (ts: list U8.t) : Tot U8.t (decreases ts) =
  match ts with
  | [] -> state
  | k :: rest -> run_record (record_step state k) rest

let rec run_record_error (ts: list U8.t) : Lemma (run_record st_error ts == st_error) =
  match ts with
  | [] -> ()
  | _ :: rest -> run_record_error rest

let run_record_close (ts: list U8.t)
  : Lemma (run_record st_close ts == st_accepted <==> ts == [tok_end]) =
  match ts with
  | [] -> ()
  | [k] -> ()
  | k :: j :: rest -> run_record_error (j :: rest); run_record_error rest

let rec run_record_members (ts: list U8.t)
  : Lemma (ensures (run_record st_key ts == st_accepted <==> record_members ts)) (decreases ts) =
  match ts with
  | k :: c :: v :: d :: rest ->
    run_record_error (c :: v :: d :: rest);
    run_record_error (v :: d :: rest);
    run_record_error (d :: rest);
    run_record_error rest;
    run_record_close rest;
    run_record_members rest
  | _ -> ()

let run_record_is_exact (ts: list U8.t)
  : Lemma (run_record st_start ts == st_accepted <==> is_record ts) =
  match ts with
  | [] -> ()
  | [o] -> ()
  | o :: k :: rest ->
    run_record_error (k :: rest);
    run_record_error rest;
    run_record_close rest;
    run_record_members (k :: rest)

// '-'? integer ('.' digits)?, the numbers that a checkpoint record contains. As in JSON, the
// integer part is 0 or has no leading zero.
let number_from (s: Seq.seq U8.t) (lo hi: nat) : prop =
  lo < hi /\ hi <= Seq.length s /\
  (uint_word s lo hi \/
   (exists (dot:nat). lo < dot /\ dot + 1 < hi /\ Seq.index s dot == 46uy /\
     uint_word s lo dot /\ digits s (dot + 1) hi))

let number_start (s: Seq.seq U8.t) (first: nat{first < Seq.length s}) : nat =
  if Seq.index s first = 45uy then first + 1 else first

fn is_number (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (first:U32.t) (stop:U32.t{U32.v first < U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns ok:bool
  ensures pts_to source #p bytes ** pure (
    ok <==> number_from bytes (number_start bytes (U32.v first)) (U32.v stop))
{
  let sign = L.peek source size first;
  let start : U32.t = (if sign = 45uy then U32.add first 1ul else first);
  let mut cursor = start;
  // Start of the current digit run: `start`, or the offset after the dot.
  let mut run_start = start;
  let mut ok = true;
  while (
    let at = !cursor;
    let good = !ok;
    U32.lt at stop && good
  )
  invariant exists* (at r:U32.t) (good:bool).
    pts_to cursor at ** pts_to run_start r ** pts_to ok good ** pts_to source #p bytes ** pure (
      U32.v start <= U32.v at /\ U32.v at <= U32.v stop /\
      (good ==> U32.v start <= U32.v r /\ U32.v r <= U32.v at /\ digits bytes (U32.v r) (U32.v at) /\
        (if r = start then U32.v at <= U32.v start + 1 \/ Seq.index bytes (U32.v start) =!= 48uy
         else U32.v start + 1 < U32.v r /\ Seq.index bytes (U32.v r - 1) == 46uy /\
           uint_word bytes (U32.v start) (U32.v r - 1))) /\
      (not good ==> ~(number_from bytes (U32.v start) (U32.v stop))))
  decreases (U32.v stop - U32.v !cursor + (if !ok then 1 else 0))
  {
    let at = !cursor;
    let ch = L.peek source size at;
    let r = !run_start;
    let lead = L.peek source size start;
    if (T.is_digit ch && not (r = start && U32.gt at start && lead = 48uy)) {
      cursor := U32.add at 1ul;
    } else if (ch = 46uy && r = start && U32.gt at start) {
      run_start := U32.add at 1ul;
      cursor := U32.add at 1ul;
    } else {
      ok := false;
    }
  };
  let good = !ok;
  let r = !run_start;
  (good && U32.lt r stop)
}
