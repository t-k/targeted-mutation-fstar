module TmtPulseText
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module Seq = FStar.Seq
module T = TmtPulseTypes
module L = TmtPulseLexer

// Characters of a JSON string: escapes, UTF-8, and what may be shown on a terminal.

// Unicode scalar values and their UTF-8 form. NUL is not a valid character here.
let valid_scalar (c: U32.t) : bool =
  U32.gt c 0ul && U32.lte c 0x10fffful && not (U32.gte c 0xd800ul && U32.lte c 0xdffful)

type utf8 = { length: U32.t; b0: U8.t; b1: U8.t; b2: U8.t; b3: U8.t }

let byte (n: U32.t{U32.v n < 256}) : (b:U8.t{U8.v b == U32.v n}) = FStar.Int.Cast.uint32_to_uint8 n
let word (b: U8.t) : (n:U32.t{U32.v n == U8.v b}) = FStar.Int.Cast.uint8_to_uint32 b

let tail (n: U32.t) : U8.t = byte (U32.add 128ul (U32.rem n 64ul))

let utf8_encode (c: U32.t) : utf8 =
  let c1 = U32.div c 64ul in
  let c2 = U32.div c1 64ul in
  let c3 = U32.div c2 64ul in
  if not (valid_scalar c) then { length = 0ul; b0 = 0uy; b1 = 0uy; b2 = 0uy; b3 = 0uy }
  else if U32.lt c 128ul then { length = 1ul; b0 = byte c; b1 = 0uy; b2 = 0uy; b3 = 0uy }
  else if U32.lt c 2048ul then
    { length = 2ul; b0 = byte (U32.add 192ul c1); b1 = tail c; b2 = 0uy; b3 = 0uy }
  else if U32.lt c 65536ul then
    { length = 3ul; b0 = byte (U32.add 224ul c2); b1 = tail c1; b2 = tail c; b3 = 0uy }
  else { length = 4ul; b0 = byte (U32.add 240ul c3); b1 = tail c2; b2 = tail c1; b3 = tail c }

type character = { code: U32.t; width: U32.t } // width 0: invalid

let bad_character : character = { code = 0ul; width = 0ul }

let scalar_or_bad (code width: U32.t) : character =
  if valid_scalar code then { code; width } else bad_character

let is_continuation (b: U8.t) : bool = U8.gte b 128uy && U8.lte b 191uy

// Appends the six payload bits of a continuation byte.
let extend (n: U32.t{U32.v n < 65536}) (b: U8.t{is_continuation b})
  : (r:U32.t{U32.v r == 64 * U32.v n + (U8.v b - 128)}) =
  U32.add (U32.mul 64ul n) (U32.sub (word b) 128ul)

let utf8_decode (b0 b1 b2 b3: U8.t) : character =
  if U8.lt b0 128uy then scalar_or_bad (word b0) 1ul
  else if U8.gte b0 194uy && U8.lte b0 223uy && is_continuation b1 then
    scalar_or_bad (extend (U32.sub (word b0) 192ul) b1) 2ul
  else if U8.gte b0 224uy && U8.lte b0 239uy && is_continuation b1 && is_continuation b2 then
    let c = extend (extend (U32.sub (word b0) 224ul) b1) b2 in
    if U32.lt c 2048ul then bad_character else scalar_or_bad c 3ul
  else if U8.gte b0 240uy && U8.lte b0 244uy && is_continuation b1 && is_continuation b2 && is_continuation b3 then
    let c = extend (extend (extend (U32.sub (word b0) 240ul) b1) b2) b3 in
    if U32.lt c 65536ul then bad_character else scalar_or_bad c 4ul
  else bad_character

// extend and (div 64, tail) undo each other.
let extend_tail (n: U32.t{U32.v n < 65536 * 64})
  : Lemma (is_continuation (tail n) /\ U32.v (U32.div n 64ul) < 65536 /\
           extend (U32.div n 64ul) (tail n) == n) =
  FStar.Math.Lemmas.euclidean_division_definition (U32.v n) 64

let tail_extend (n: U32.t{U32.v n < 65536}) (b: U8.t{is_continuation b})
  : Lemma (U32.div (extend n b) 64ul == n /\ tail (extend n b) == b) =
  FStar.Math.Lemmas.lemma_div_plus (U8.v b - 128) (U32.v n) 64;
  FStar.Math.Lemmas.lemma_mod_plus (U8.v b - 128) (U32.v n) 64

// Every character has an encoding that decodes to itself, whatever bytes follow it.
let utf8_complete (c: U32.t) (x1 x2 x3: U8.t)
  : Lemma (requires valid_scalar c)
          (ensures (let e = utf8_encode c in
                    utf8_decode e.b0 (if U32.gt e.length 1ul then e.b1 else x1)
                      (if U32.gt e.length 2ul then e.b2 else x2)
                      (if U32.gt e.length 3ul then e.b3 else x3) == { code = c; width = e.length })) =
  let c1 = U32.div c 64ul in
  extend_tail c; extend_tail c1; extend_tail (U32.div c1 64ul)

// Only encodings are accepted: overlong forms, surrogates, and stray bytes are not.
let utf8_sound (b0 b1 b2 b3: U8.t)
  : Lemma (let r = utf8_decode b0 b1 b2 b3 in
           let e = utf8_encode r.code in
           U32.v r.width > 0 ==>
             valid_scalar r.code /\ e.length == r.width /\ e.b0 == b0 /\
             (U32.v r.width > 1 ==> e.b1 == b1) /\ (U32.v r.width > 2 ==> e.b2 == b2) /\
             (U32.v r.width > 3 ==> e.b3 == b3)) =
  if U8.lt b0 128uy || not (is_continuation b1) then ()
  else if U8.gte b0 194uy && U8.lte b0 223uy then tail_extend (U32.sub (word b0) 192ul) b1
  else if not (is_continuation b2) then ()
  else if U8.gte b0 224uy && U8.lte b0 239uy then begin
    let n = U32.sub (word b0) 224ul in
    tail_extend n b1; tail_extend (extend n b1) b2
  end
  else if U8.gte b0 240uy && U8.lte b0 244uy && is_continuation b3 then begin
    let n = U32.sub (word b0) 240ul in
    tail_extend n b1; tail_extend (extend n b1) b2; tail_extend (extend (extend n b1) b2) b3
  end

let hex_digit (b: U8.t) : (n:U32.t{(U32.v n < 16 <==> T.is_hex_digit b) /\ U32.v n <= 16}) =
  if T.is_digit b then U32.sub (word b) 48ul
  else if U8.gte b 65uy && U8.lte b 70uy then U32.sub (word b) 55ul
  else if U8.gte b 97uy && U8.lte b 102uy then U32.sub (word b) 87ul
  else 16ul

// The value of four hexadecimal digits, or 65536.
let hex4 (a b c d: U8.t)
  : (n:U32.t{U32.v n <= 65536 /\
      (U32.v n < 65536 <==> (T.is_hex_digit a /\ T.is_hex_digit b /\ T.is_hex_digit c /\ T.is_hex_digit d))}) =
  let a = hex_digit a in
  let b = hex_digit b in
  let c = hex_digit c in
  let d = hex_digit d in
  if U32.lt a 16ul && U32.lt b 16ul && U32.lt c 16ul && U32.lt d 16ul then
    U32.add (U32.mul a 4096ul) (U32.add (U32.mul b 256ul) (U32.add (U32.mul c 16ul) d))
  else 65536ul

let short_escape (b: U8.t) : U32.t =
  if b = 34uy || b = 92uy || b = 47uy then word b
  else if b = 98uy then 8ul
  else if b = 102uy then 12ul
  else if b = 110uy then 10ul
  else if b = 114uy then 13ul
  else if b = 116uy then 9ul
  else 0ul

let is_high_surrogate (c: U32.t) : bool = U32.gte c 0xd800ul && U32.lte c 0xdbfful
let is_low_surrogate (c: U32.t) : bool = U32.gte c 0xdc00ul && U32.lte c 0xdffful

let join_surrogates (high: U32.t{is_high_surrogate high}) (low: U32.t{is_low_surrogate low}) : U32.t =
  U32.add 65536ul (U32.add (U32.mul (U32.sub high 0xd800ul) 1024ul) (U32.sub low 0xdc00ul))

// The byte `k` places after `at`, or 0 from offset `stop` on.
let byte_at (s: Seq.seq U8.t) (stop at k: nat) : U8.t =
  if at + k < stop && stop <= Seq.length s then Seq.index s (at + k) else 0uy

// One character of a JSON string body that ends at `stop`.
let character_at (s: Seq.seq U8.t) (stop at: nat) : character =
  let b (k: nat) : U8.t = byte_at s stop at k in
  if U8.lt (b 0) 32uy || b 0 = 34uy then bad_character
  else if b 0 = 92uy then
    if b 1 = 117uy then
      let high = hex4 (b 2) (b 3) (b 4) (b 5) in
      if is_high_surrogate high then
        let low = hex4 (b 8) (b 9) (b 10) (b 11) in
        if b 6 = 92uy && b 7 = 117uy && is_low_surrogate low
        then scalar_or_bad (join_surrogates high low) 12ul
        else bad_character
      else if U32.lt high 65536ul then scalar_or_bad high 6ul
      else bad_character
    else scalar_or_bad (short_escape (b 1)) 2ul
  else utf8_decode (b 0) (b 1) (b 2) (b 3)

// An accepted character lies inside the string, so a truncated escape never reads past it.
let character_inside (s: Seq.seq U8.t) (stop at: nat)
  : Lemma (let r = character_at s stop at in
           (U32.v r.width > 0 ==> valid_scalar r.code /\ at + U32.v r.width <= stop) /\
           (U32.v r.width == 0 ==> r == bad_character)) = ()

fn peek_until (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (stop:U32.t{U32.v stop <= U32.v size})
  (at:U32.t{U32.v at <= U32.v stop}) (k:U32.t) (#p:perm)
  requires pts_to source #p bytes
  returns b:U8.t
  ensures pts_to source #p bytes ** pure (b == byte_at bytes (U32.v stop) (U32.v at) (U32.v k))
{
  if (U32.lt k (U32.sub stop at)) {
    L.peek source size (U32.add at k)
  } else {
    0uy
  }
}

// Decodes the character at `at` in a string body whose closing quote is at `stop`.
fn next_character (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (stop:U32.t{U32.v stop <= U32.v size})
  (at:U32.t{U32.v at <= U32.v stop}) (#p:perm)
  requires pts_to source #p bytes
  returns r:character
  ensures pts_to source #p bytes ** pure (
    r == character_at bytes (U32.v stop) (U32.v at) /\
    (U32.v r.width > 0 ==> valid_scalar r.code /\ U32.v at + U32.v r.width <= U32.v stop))
{
  character_inside bytes (U32.v stop) (U32.v at);
  let b0 = peek_until source size stop at 0ul;
  let b1 = peek_until source size stop at 1ul;
  let b2 = peek_until source size stop at 2ul;
  let b3 = peek_until source size stop at 3ul;
  if (U8.lt b0 32uy || b0 = 34uy) {
    bad_character
  } else if (b0 = 92uy) {
    if (b1 = 117uy) {
      let b4 = peek_until source size stop at 4ul;
      let b5 = peek_until source size stop at 5ul;
      let high = hex4 b2 b3 b4 b5;
      if (is_high_surrogate high) {
        let b6 = peek_until source size stop at 6ul;
        let b7 = peek_until source size stop at 7ul;
        let b8 = peek_until source size stop at 8ul;
        let b9 = peek_until source size stop at 9ul;
        let b10 = peek_until source size stop at 10ul;
        let b11 = peek_until source size stop at 11ul;
        let low = hex4 b8 b9 b10 b11;
        if (b6 = 92uy && b7 = 117uy && is_low_surrogate low) {
          scalar_or_bad (join_surrogates high low) 12ul
        } else {
          bad_character
        }
      } else if (U32.lt high 65536ul) {
        scalar_or_bad high 6ul
      } else {
        bad_character
      }
    } else {
      scalar_or_bad (short_escape b1) 2ul
    }
  } else {
    utf8_decode b0 b1 b2 b3
  }
}

let starts_with_bom (s: Seq.seq U8.t) : bool =
  Seq.length s >= 3 && Seq.index s 0 = 239uy && Seq.index s 1 = 187uy && Seq.index s 2 = 191uy

// Offset of the document after an optional UTF-8 byte order mark.
fn document_start (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (#p:perm)
  requires pts_to source #p bytes
  returns start:U32.t
  ensures pts_to source #p bytes ** pure (
    U32.v start <= U32.v size /\ U32.v start == (if starts_with_bom bytes then 3 else 0))
{
  if (U32.gte size 3ul) {
    let b0 = L.peek source size 0ul;
    let b1 = L.peek source size 1ul;
    let b2 = L.peek source size 2ul;
    if (b0 = 239uy && b1 = 187uy && b2 = 191uy) { 3ul } else { 0ul }
  } else {
    0ul
  }
}

// Characters that could disturb a terminal: C0, DEL, C1, and line or direction controls.
let is_unprintable (c: U32.t) : bool =
  U32.lt c 32ul || (U32.gte c 127ul && U32.lte c 159ul) || c = 0x61cul ||
  c = 0x200eul || c = 0x200ful || (U32.gte c 0x2028ul && U32.lte c 0x202eul) ||
  (U32.gte c 0x2066ul && U32.lte c 0x2069ul) || c = 0xfefful
