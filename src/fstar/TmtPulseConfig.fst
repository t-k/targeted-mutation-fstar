module TmtPulseConfig
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module U64 = FStar.UInt64
module Seq = FStar.Seq
module T = TmtPulseTypes
module L = TmtPulseLexer

// Strict reader for the project configuration: one JSON object whose values are
// strings, unsigned integers, booleans, or arrays of strings.

let tok_end : U8.t = 0uy
let tok_invalid : U8.t = 1uy
let tok_lbrace : U8.t = 2uy
let tok_rbrace : U8.t = 3uy
let tok_lbracket : U8.t = 4uy
let tok_rbracket : U8.t = 5uy
let tok_colon : U8.t = 6uy
let tok_comma : U8.t = 7uy
let tok_string : U8.t = 8uy
let tok_uint : U8.t = 9uy
let tok_true : U8.t = 10uy
let tok_false : U8.t = 11uy
let tok_other : U8.t = 12uy // null, negative or fractional numbers, bare words

type token = { kind: U8.t; first: U32.t; stop: U32.t }

let punct_kind (ch: U8.t) : U8.t =
  if ch = 123uy then tok_lbrace
  else if ch = 125uy then tok_rbrace
  else if ch = 91uy then tok_lbracket
  else if ch = 93uy then tok_rbracket
  else if ch = 58uy then tok_colon
  else if ch = 44uy then tok_comma
  else tok_invalid

let is_word_byte (ch: U8.t) : bool =
  T.is_alpha ch || T.is_digit ch || ch = 43uy || ch = 45uy || ch = 46uy || ch = 95uy

let digits (s: Seq.seq U8.t) (lo hi: nat) : prop =
  hi <= Seq.length s /\ (forall (i:nat). lo <= i /\ i < hi ==> T.is_digit (Seq.index s i))

let printable (s: Seq.seq U8.t) (lo hi: nat) : prop =
  hi <= Seq.length s /\ (forall (i:nat). lo <= i /\ i < hi ==> U8.v (Seq.index s i) >= 32)

let blank (s: Seq.seq U8.t) (lo hi: nat) : prop =
  hi <= Seq.length s /\ (forall (i:nat). lo <= i /\ i < hi ==> T.is_space (Seq.index s i))

// The offset after the first unescaped quote, or None when the string is unterminated or
// contains a raw control character. `escaped` says whether a backslash precedes `at`.
let rec closing_quote (s: Seq.seq U8.t) (at: nat) (escaped: bool)
  : Tot (option nat) (decreases (Seq.length s - at)) =
  if at >= Seq.length s then None
  else
    let ch = Seq.index s at in
    if U8.v ch < 32 then None
    else if ch = 34uy && not escaped then Some (at + 1)
    else closing_quote s (at + 1) (ch = 92uy && not escaped)

let quoted_stop (s: Seq.seq U8.t) (first: nat) : nat =
  match closing_quote s (first + 1) false with
  | Some stop -> stop
  | None -> first

// The longest run of word bytes that starts at `first`.
let word_span (s: Seq.seq U8.t) (first stop: nat) : prop =
  first < stop /\ stop <= Seq.length s /\
  (forall (i:nat). first <= i /\ i < stop ==> is_word_byte (Seq.index s i)) /\
  (stop < Seq.length s ==> not (is_word_byte (Seq.index s stop)))

let uint_word (s: Seq.seq U8.t) (first stop: nat) : prop =
  first < stop /\ digits s first stop /\ (stop == first + 1 \/ Seq.index s first =!= 48uy)

let true_word (s: Seq.seq U8.t) (first stop: nat) : prop =
  stop <= Seq.length s /\ stop == first + 4 /\ Seq.index s first == 116uy /\
  Seq.index s (first + 1) == 114uy /\ Seq.index s (first + 2) == 117uy /\ Seq.index s (first + 3) == 101uy

let false_word (s: Seq.seq U8.t) (first stop: nat) : prop =
  stop <= Seq.length s /\ stop == first + 5 /\ Seq.index s first == 102uy /\
  Seq.index s (first + 1) == 97uy /\ Seq.index s (first + 2) == 108uy /\
  Seq.index s (first + 3) == 115uy /\ Seq.index s (first + 4) == 101uy

let word_kind_ok (s: Seq.seq U8.t) (first stop: nat) (kind: U8.t) : prop =
  (kind == tok_uint <==> uint_word s first stop) /\
  (kind == tok_true <==> true_word s first stop) /\
  (kind == tok_false <==> false_word s first stop) /\
  (kind == tok_uint \/ kind == tok_true \/ kind == tok_false \/ kind == tok_other)

// The only token that can follow offset `start`; token_unique shows that nothing is left open.
let token_ok (s: Seq.seq U8.t) (start: nat) (t: token) : prop =
  let first = U32.v t.first in
  let stop = U32.v t.stop in
  start <= first /\ first <= stop /\ stop <= Seq.length s /\ blank s start first /\
  (if first = Seq.length s then t.kind == tok_end /\ stop == first
   else
     let ch = Seq.index s first in
     not (T.is_space ch) /\
     (if ch = 34uy then
        stop == quoted_stop s first /\ t.kind == (if stop = first then tok_invalid else tok_string)
      else if is_word_byte ch then word_span s first stop /\ word_kind_ok s first stop t.kind
      else t.kind == punct_kind ch /\ stop == (if t.kind = tok_invalid then first else first + 1)))

let token_unique (s: Seq.seq U8.t) (start: nat) (a b: token)
  : Lemma (requires token_ok s start a /\ token_ok s start b) (ensures a == b) =
  assert (U32.v a.first == U32.v b.first);
  assert (U32.v a.stop == U32.v b.stop)

let rec closing_quote_shape (s: Seq.seq U8.t) (at: nat) (escaped: bool)
  : Lemma (ensures (match closing_quote s at escaped with
                    | Some stop -> at < stop /\ stop <= Seq.length s /\ Seq.index s (stop - 1) == 34uy /\
                        printable s at stop
                    | None -> True)) (decreases (Seq.length s - at)) =
  if at >= Seq.length s then ()
  else
    let ch = Seq.index s at in
    if U8.v ch < 32 || (ch = 34uy && not escaped) then ()
    else closing_quote_shape s (at + 1) (ch = 92uy && not escaped)

// What the host relies on: tokens consume input, strings are quoted, integers are digits.
let token_shape (s: Seq.seq U8.t) (start: nat) (t: token)
  : Lemma (requires token_ok s start t)
          (ensures (let first = U32.v t.first in
                    let stop = U32.v t.stop in
                    U8.v t.kind <= 12 /\
                    (t.kind =!= tok_end /\ t.kind =!= tok_invalid ==> first < stop) /\
                    (t.kind == tok_string ==>
                      first + 2 <= stop /\ Seq.index s first == 34uy /\ Seq.index s (stop - 1) == 34uy /\
                      printable s first stop) /\
                    (t.kind == tok_uint ==> digits s first stop))) =
  closing_quote_shape s (U32.v t.first + 1) false

fn skip_blank (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (
    U32.v start <= U32.v stop /\ U32.v stop <= U32.v size /\
    blank bytes (U32.v start) (U32.v stop) /\
    (U32.v stop < U32.v size ==> not (T.is_space (Seq.index bytes (U32.v stop)))))
{
  let mut cursor = start;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = L.peek source size at;
      T.is_space ch
    } else { false }
  )
  invariant exists* (at:U32.t). pts_to cursor at ** pts_to source #p bytes ** pure (
    U32.v start <= U32.v at /\ U32.v at <= U32.v size /\ blank bytes (U32.v start) (U32.v at))
  decreases (U32.v size - U32.v !cursor)
  {
    cursor := U32.add !cursor 1ul;
  };
  !cursor
}

// Returns the offset after the closing quote, or `first` when the string is unterminated
// or contains a raw control character. Escapes are decoded by the host.
fn string_stop (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (first:U32.t{U32.v first < U32.v size /\ Seq.index bytes (U32.v first) == 34uy}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (
    U32.v stop <= U32.v size /\
    U32.v stop == quoted_stop bytes (U32.v first) /\
    (stop == first \/ (U32.v first + 2 <= U32.v stop /\
      Seq.index bytes (U32.v stop - 1) == 34uy /\ printable bytes (U32.v first) (U32.v stop))))
{
  let mut cursor = U32.add first 1ul;
  let mut escaped = false;
  let mut result = first;
  let mut running = true;
  while (!running)
  invariant exists* (at:U32.t) (e:bool) (r:U32.t) (go:bool).
    pts_to cursor at ** pts_to escaped e ** pts_to result r ** pts_to running go **
    pts_to source #p bytes ** pure (
      U32.v first < U32.v at /\ U32.v at <= U32.v size /\
      printable bytes (U32.v first) (U32.v at) /\ U32.v r <= U32.v size /\
      (go ==> r == first /\
        closing_quote bytes (U32.v at) e == closing_quote bytes (U32.v first + 1) false) /\
      (not go ==> U32.v r == quoted_stop bytes (U32.v first)) /\
      (r == first \/ (U32.v first + 2 <= U32.v r /\
        Seq.index bytes (U32.v r - 1) == 34uy /\ printable bytes (U32.v first) (U32.v r))))
  decreases (U32.v size - U32.v !cursor + (if !running then 1 else 0))
  {
    let at = !cursor;
    if (U32.lt at size) {
      let ch = L.peek source size at;
      if (U8.lt ch 32uy) {
        running := false;
      } else {
        let next = U32.add at 1ul;
        let e = !escaped;
        if (ch = 34uy && not e) {
          result := next;
          running := false;
        } else {
          escaped := (ch = 92uy && not e);
        };
        cursor := next;
      }
    } else {
      running := false;
    }
  };
  !result
}

fn word_token (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (first:U32.t{U32.v first < U32.v size /\ is_word_byte (Seq.index bytes (U32.v first))}) (#p:perm)
  requires pts_to source #p bytes
  returns t:token
  ensures pts_to source #p bytes ** pure (t.first == first /\
    word_span bytes (U32.v first) (U32.v t.stop) /\
    word_kind_ok bytes (U32.v first) (U32.v t.stop) t.kind)
{
  let mut cursor = first;
  let mut numeric = true;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = L.peek source size at;
      is_word_byte ch
    } else { false }
  )
  invariant exists* (at:U32.t) (n:bool).
    pts_to cursor at ** pts_to numeric n ** pts_to source #p bytes ** pure (
      U32.v first <= U32.v at /\ U32.v at <= U32.v size /\
      (forall (i:nat). U32.v first <= i /\ i < U32.v at ==> is_word_byte (Seq.index bytes i)) /\
      (n <==> digits bytes (U32.v first) (U32.v at)))
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let ch = L.peek source size at;
    if (not (T.is_digit ch)) { numeric := false; };
    cursor := U32.add at 1ul;
  };
  let stop = !cursor;
  let n = !numeric;
  let c0 = L.peek source size first;
  assert (pure (U32.v first < U32.v stop));
  let len = U32.sub stop first;
  if (n) {
    if (c0 = 48uy && U32.gt len 1ul) {
      ({ kind = tok_other; first; stop })
    } else {
      ({ kind = tok_uint; first; stop })
    }
  } else if (len = 4ul) {
    let c1 = L.peek source size (U32.add first 1ul);
    let c2 = L.peek source size (U32.add first 2ul);
    let c3 = L.peek source size (U32.add first 3ul);
    if (c0 = 116uy && c1 = 114uy && c2 = 117uy && c3 = 101uy) {
      ({ kind = tok_true; first; stop })
    } else {
      ({ kind = tok_other; first; stop })
    }
  } else if (len = 5ul) {
    let c1 = L.peek source size (U32.add first 1ul);
    let c2 = L.peek source size (U32.add first 2ul);
    let c3 = L.peek source size (U32.add first 3ul);
    let c4 = L.peek source size (U32.add first 4ul);
    if (c0 = 102uy && c1 = 97uy && c2 = 108uy && c3 = 115uy && c4 = 101uy) {
      ({ kind = tok_false; first; stop })
    } else {
      ({ kind = tok_other; first; stop })
    }
  } else {
    ({ kind = tok_other; first; stop })
  }
}

fn next_token (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns t:token
  ensures pts_to source #p bytes ** pure (token_ok bytes (U32.v start) t)
{
  let first = skip_blank source size start;
  if (U32.lt first size) {
    let ch = L.peek source size first;
    if (ch = 34uy) {
      let stop = string_stop source size first;
      if (stop = first) {
        ({ kind = tok_invalid; first; stop = first })
      } else {
        ({ kind = tok_string; first; stop })
      }
    } else if (is_word_byte ch) {
      word_token source size first
    } else {
      let kind = punct_kind ch;
      if (kind = tok_invalid) {
        ({ kind = tok_invalid; first; stop = first })
      } else {
        ({ kind; first; stop = U32.add first 1ul })
      }
    }
  } else {
    ({ kind = tok_end; first; stop = first })
  }
}

// Grammar: '{' [ string ':' value { ',' string ':' value } ] '}' end
let st_start : U8.t = 0uy
let st_first_key : U8.t = 1uy
let st_key : U8.t = 2uy
let st_colon : U8.t = 3uy
let st_value : U8.t = 4uy
let st_after_value : U8.t = 5uy
let st_first_item : U8.t = 6uy
let st_item : U8.t = 7uy
let st_after_item : U8.t = 8uy
let st_close : U8.t = 9uy
let st_accepted : U8.t = 10uy
let st_error : U8.t = 11uy

let is_scalar (kind: U8.t) : bool =
  kind = tok_string || kind = tok_uint || kind = tok_true || kind = tok_false

let grammar_step (state kind: U8.t) : U8.t =
  if state = st_start then (if kind = tok_lbrace then st_first_key else st_error)
  else if state = st_first_key then
    (if kind = tok_string then st_colon else if kind = tok_rbrace then st_close else st_error)
  else if state = st_key then (if kind = tok_string then st_colon else st_error)
  else if state = st_colon then (if kind = tok_colon then st_value else st_error)
  else if state = st_value then
    (if is_scalar kind then st_after_value else if kind = tok_lbracket then st_first_item else st_error)
  else if state = st_after_value then
    (if kind = tok_comma then st_key else if kind = tok_rbrace then st_close else st_error)
  else if state = st_first_item then
    (if kind = tok_string then st_after_item else if kind = tok_rbracket then st_after_value else st_error)
  else if state = st_item then (if kind = tok_string then st_after_item else st_error)
  else if state = st_after_item then
    (if kind = tok_comma then st_item else if kind = tok_rbracket then st_after_value else st_error)
  else if state = st_close then (if kind = tok_end then st_accepted else st_error)
  else st_error

// Grammar derivations over token kinds, independent of the state machine.
let rec items_after (ts: list U8.t) : Tot (option (list U8.t)) (decreases ts) =
  match ts with
  | k :: rest ->
    if k = tok_rbracket then Some rest
    else if k = tok_comma then
      (match rest with
       | s :: rest' -> if s = tok_string then items_after rest' else None
       | [] -> None)
    else None
  | [] -> None

let value_rest (ts: list U8.t) : option (list U8.t) =
  match ts with
  | k :: rest ->
    if is_scalar k then Some rest
    else if k = tok_lbracket then
      (match rest with
       | s :: rest' ->
         if s = tok_rbracket then Some rest' else if s = tok_string then items_after rest' else None
       | [] -> None)
    else None
  | [] -> None

let rec items_after_shorter (ts: list U8.t)
  : Lemma (ensures (match items_after ts with
                    | Some r -> FStar.List.Tot.length r < FStar.List.Tot.length ts
                    | None -> True)) (decreases ts) =
  match ts with
  | k :: s :: rest -> if k = tok_comma && s = tok_string then items_after_shorter rest else ()
  | _ -> ()

let value_rest_shorter (ts: list U8.t)
  : Lemma (match value_rest ts with
           | Some r -> FStar.List.Tot.length r < FStar.List.Tot.length ts
           | None -> True) =
  match ts with
  | _ :: _ :: rest -> items_after_shorter rest
  | _ -> ()

let rec members (ts: list U8.t) : Tot bool (decreases (FStar.List.Tot.length ts)) =
  match ts with
  | k :: c :: rest ->
    if k = tok_string && c = tok_colon then begin
      value_rest_shorter rest;
      match value_rest rest with
      | Some (d :: rest') ->
        if d = tok_rbrace then rest' = [tok_end]
        else if d = tok_comma then members rest'
        else false
      | _ -> false
    end else false
  | _ -> false

let is_config_document (ts: list U8.t) : bool =
  match ts with
  | o :: rest -> o = tok_lbrace && (rest = [tok_rbrace; tok_end] || members rest)
  | [] -> false

let rec run (state: U8.t) (ts: list U8.t) : Tot U8.t (decreases ts) =
  match ts with
  | [] -> state
  | k :: rest -> run (grammar_step state k) rest

let rec run_error (ts: list U8.t) : Lemma (run st_error ts == st_error) =
  match ts with
  | [] -> ()
  | _ :: rest -> run_error rest

let run_accepted (ts: list U8.t) : Lemma (run st_accepted ts == st_accepted <==> ts == []) =
  match ts with
  | [] -> ()
  | _ :: rest -> run_error rest

let run_close (ts: list U8.t) : Lemma (run st_close ts == st_accepted <==> ts == [tok_end]) =
  match ts with
  | [] -> ()
  | k :: rest -> run_error rest; run_accepted rest

let rec run_items (ts: list U8.t)
  : Lemma (ensures (match items_after ts with
                    | Some r -> run st_after_item ts == run st_after_value r
                    | None -> run st_after_item ts =!= st_accepted)) (decreases ts) =
  match ts with
  | [] -> ()
  | [k] -> ()
  | k :: s :: rest ->
    run_error (s :: rest);
    run_error rest;
    if k = tok_comma && s = tok_string then run_items rest

let run_value (ts: list U8.t)
  : Lemma (match value_rest ts with
           | Some r -> run st_value ts == run st_after_value r
           | None -> run st_value ts =!= st_accepted) =
  match ts with
  | [] -> ()
  | [k] -> ()
  | k :: s :: rest ->
    run_error (s :: rest);
    run_error rest;
    if k = tok_lbracket && s = tok_string then run_items rest

let rec run_members (ts: list U8.t)
  : Lemma (ensures (run st_key ts == st_accepted <==> members ts))
          (decreases (FStar.List.Tot.length ts)) =
  match ts with
  | [] -> ()
  | [k] -> ()
  | k :: c :: rest ->
    run_error (c :: rest);
    run_error rest;
    if k = tok_string && c = tok_colon then begin
      run_value rest;
      value_rest_shorter rest;
      match value_rest rest with
      | Some (d :: rest') ->
        run_error rest';
        run_close rest';
        if d = tok_comma then run_members rest'
      | _ -> ()
    end

// The host feeds tokens to grammar_step until st_accepted or st_error.
let run_is_exact (ts: list U8.t)
  : Lemma (run st_start ts == st_accepted <==> is_config_document ts) =
  match ts with
  | [] -> ()
  | [o] -> ()
  | o :: k :: rest ->
    run_error (k :: rest);
    run_error rest;
    run_close rest;
    run_members (k :: rest)

// Declared type of a configuration key.
let ty_string : U8.t = 1uy
let ty_uint : U8.t = 2uy
let ty_bool : U8.t = 3uy
let ty_list : U8.t = 4uy

// A list key also accepts a single string.
let value_has_type (ty kind: U8.t)
  : Tot (r:bool{r <==>
      ((ty == ty_string /\ kind == tok_string) \/ (ty == ty_uint /\ kind == tok_uint) \/
       (ty == ty_bool /\ (kind == tok_true \/ kind == tok_false)) \/
       (ty == ty_list /\ (kind == tok_string \/ kind == tok_lbracket)))}) =
  if ty = ty_string then kind = tok_string
  else if ty = ty_uint then kind = tok_uint
  else if ty = ty_bool then kind = tok_true || kind = tok_false
  else if ty = ty_list then kind = tok_string || kind = tok_lbracket
  else false

let digit (ch: U8.t) : nat = if T.is_digit ch then U8.v ch - 48 else 0

let rec decimal (s: Seq.seq U8.t) (lo: nat) (hi: nat{hi <= Seq.length s}) : Tot nat (decreases hi) =
  if hi <= lo then 0 else 10 * decimal s lo (hi - 1) + digit (Seq.index s (hi - 1))

let rec decimal_grows (s: Seq.seq U8.t) (lo mid: nat) (hi: nat{mid <= hi /\ hi <= Seq.length s})
  : Lemma (ensures decimal s lo mid <= decimal s lo hi) (decreases hi) =
  if hi = mid || hi <= lo then () else decimal_grows s lo mid (hi - 1)

type bounded_uint = { in_range: bool; value: U32.t }

// Decimal value of a tok_uint span, reported as out of range exactly when it is outside
// [low, high]. Arbitrarily long digit strings cannot wrap around.
fn read_uint (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (first:U32.t) (stop:U32.t{U32.v first < U32.v stop /\ U32.v stop <= U32.v size /\
    digits bytes (U32.v first) (U32.v stop)})
  (low high:U32.t) (#p:perm)
  requires pts_to source #p bytes
  returns r:bounded_uint
  ensures pts_to source #p bytes ** pure (
    let n = decimal bytes (U32.v first) (U32.v stop) in
    (r.in_range <==> (U32.v low <= n /\ n <= U32.v high)) /\
    (r.in_range ==> U32.v r.value == n))
{
  let mut cursor = first;
  let mut acc : U64.t = 0uL;
  let mut fits = true;
  let limit = FStar.Int.Cast.uint32_to_uint64 high;
  while (
    let at = !cursor;
    let ok = !fits;
    U32.lt at stop && ok
  )
  invariant exists* (at:U32.t) (v:U64.t) (ok:bool).
    pts_to cursor at ** pts_to acc v ** pts_to fits ok ** pts_to source #p bytes ** pure (
      U32.v first <= U32.v at /\ U32.v at <= U32.v stop /\
      (ok ==> U64.v v == decimal bytes (U32.v first) (U32.v at) /\ U64.v v <= U32.v high) /\
      (not ok ==> decimal bytes (U32.v first) (U32.v at) > U32.v high))
  decreases (U32.v stop - U32.v !cursor)
  {
    let at = !cursor;
    let ch = L.peek source size at;
    let v = !acc;
    let d = FStar.Int.Cast.uint8_to_uint64 (U8.sub ch 48uy);
    let next = U64.add (U64.mul v 10uL) d;
    acc := next;
    fits := U64.lte next limit;
    cursor := U32.add at 1ul;
  };
  let at = !cursor;
  let v = !acc;
  let ok = !fits;
  decimal_grows bytes (U32.v first) (U32.v at) (U32.v stop);
  if (ok) {
    let value = FStar.Int.Cast.uint64_to_uint32 v;
    ({ in_range = U32.lte low value; value })
  } else {
    ({ in_range = false; value = 0ul })
  }
}

// A whole command line argument as a decimal integer. Leading zeros are allowed.
fn read_arg (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (low high:U32.t) (#p:perm)
  requires pts_to source #p bytes
  returns r:bounded_uint
  ensures pts_to source #p bytes ** pure (
    let n = decimal bytes 0 (U32.v size) in
    (r.in_range <==> (U32.v size > 0 /\ digits bytes 0 (U32.v size) /\ U32.v low <= n /\ n <= U32.v high)) /\
    (r.in_range ==> U32.v r.value == n))
{
  let mut cursor = 0ul;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = L.peek source size at;
      T.is_digit ch
    } else { false }
  )
  invariant exists* (at:U32.t). pts_to cursor at ** pts_to source #p bytes ** pure (
    U32.v at <= U32.v size /\ digits bytes 0 (U32.v at))
  decreases (U32.v size - U32.v !cursor)
  {
    cursor := U32.add !cursor 1ul;
  };
  let stop = !cursor;
  if (stop = size && U32.gt size 0ul) {
    read_uint source size 0ul size low high
  } else {
    ({ in_range = false; value = 0ul })
  }
}
