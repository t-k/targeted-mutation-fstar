module TmtPulseLexer
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module Size = FStar.SizeT
module Seq = FStar.Seq
module T = TmtPulseTypes

fn peek (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (at:U32.t) (#p:perm)
  requires pts_to source #p bytes
  returns byte:U8.t
  ensures pts_to source #p bytes ** pure (byte ==
    (if U32.v at < U32.v size then Seq.index bytes (U32.v at) else 0uy))
{
  pts_to_len source #p #bytes;
  if (U32.lt at size) { source.(Size.uint32_to_sizet at) }
  else { 0uy }
}

// Advance past a line comment starting at `start` (stops at '\n' or `size`).
fn skip_line_comment (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = peek source size at;
      ch <> 10uy
    } else { false }
  )
  invariant exists* (at:U32.t). pts_to cursor at ** pts_to source #p bytes ** pure (
    U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    cursor := U32.add !cursor 1ul;
  };
  !cursor
}

// Skip nested F* block comments `(* ... (* ... *) ... *)`.
// Caller passes `start` pointing right after the opening `(*`.
fn skip_nested_block_comment (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  let mut depth : U32.t = 1ul;
  while (
    let at = !cursor;
    let d = !depth;
    U32.lt at size && U32.gt d 0ul
  )
  invariant exists* (at:U32.t) (d:U32.t).
    pts_to cursor at ** pts_to depth d ** pts_to source #p bytes ** pure (
      U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let c0 = peek source size at;
    let next1 = U32.add at 1ul;
    let c1 = peek source size next1;
    if (c0 = 40uy && c1 = 42uy && U32.lt next1 size) {
      // Nested "(*"
      let d = !depth;
      if (U32.lt d 1000000ul) { depth := U32.add d 1ul; };
      cursor := U32.add at 2ul;
    } else if (c0 = 42uy && c1 = 41uy && U32.lt next1 size) {
      // Closing "*)"
      let d = !depth;
      if (U32.gt d 0ul) { depth := U32.sub d 1ul; };
      cursor := U32.add at 2ul;
    } else {
      cursor := U32.add at 1ul;
    }
  };
  !cursor
}

// Skip C block comment `/* ... */`. Caller passes `start` right after `/*`.
fn skip_c_block_comment (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  let mut done = false;
  while (
    let at = !cursor;
    let d = !done;
    U32.lt at size && not d
  )
  invariant exists* (at:U32.t) (d:bool).
    pts_to cursor at ** pts_to done d ** pts_to source #p bytes ** pure (
      U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let c0 = peek source size at;
    let next1 = U32.add at 1ul;
    let c1 = peek source size next1;
    if (c0 = 42uy && c1 = 47uy && U32.lt next1 size) {
      cursor := U32.add at 2ul;
      done := true;
    } else {
      cursor := U32.add at 1ul;
    }
  };
  !cursor
}

// Skip a double-quoted string literal. Caller passes `start` right after opening `"`.
fn skip_string_literal (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  let mut done = false;
  while (
    let at = !cursor;
    let d = !done;
    U32.lt at size && not d
  )
  invariant exists* (at:U32.t) (d:bool).
    pts_to cursor at ** pts_to done d ** pts_to source #p bytes ** pure (
      U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let ch = peek source size at;
    if (ch = 92uy) {
      // Backslash escape: skip 2 bytes if available, else 1.
      let next1 = U32.add at 1ul;
      if (U32.lt next1 size) { cursor := U32.add at 2ul; }
      else { cursor := next1; }
    } else if (ch = 34uy) {
      cursor := U32.add at 1ul;
      done := true;
    } else {
      cursor := U32.add at 1ul;
    }
  };
  !cursor
}

// Check if `start` (pointing at `'`) is a character literal `'x'` or `'\x'` rather than a type variable `'a`.
// Returns end position after closing `'` if char literal, else `start`.
fn try_skip_char_literal (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  if (U32.lt start size && U32.gte (U32.sub size start) 3ul) {
    let c0 = peek source size start;
    let c1 = peek source size (U32.add start 1ul);
    let c2 = peek source size (U32.add start 2ul);
    if (c0 = 39uy && c1 = 92uy && U32.gte (U32.sub size start) 4ul) {
      let c3 = peek source size (U32.add start 3ul);
      if (c3 = 39uy) { U32.add start 4ul } else { start }
    } else if (c0 = 39uy && c1 <> 39uy && c1 <> 10uy && c2 = 39uy) {
      U32.add start 3ul
    } else {
      start
    }
  } else {
    start
  }
}

// Scan an F*/Pulse identifier starting at `start`.
fn scan_ident_end (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = peek source size at;
      T.is_ident_continue ch
    } else { false }
  )
  invariant exists* (at:U32.t). pts_to cursor at ** pts_to source #p bytes ** pure (
    U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    cursor := U32.add !cursor 1ul;
  };
  !cursor
}

// Scan an integer literal (decimal digits + optional F* suffix such as ul, uy, us, uL, sz, l, y, s, L).
fn scan_int_literal_end (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes}) (start:U32.t{U32.v start <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns stop:U32.t
  ensures pts_to source #p bytes ** pure (U32.v start <= U32.v stop /\ U32.v stop <= U32.v size)
{
  let mut cursor = start;
  while (
    let at = !cursor;
    if (U32.lt at size) {
      let ch = peek source size at;
      T.is_digit ch || ch = 95uy
    } else { false }
  )
  invariant exists* (at:U32.t). pts_to cursor at ** pts_to source #p bytes ** pure (
    U32.v start <= U32.v at /\ U32.v at <= U32.v size)
  decreases (U32.v size - U32.v !cursor)
  {
    cursor := U32.add !cursor 1ul;
  };
  // Check for optional F* machine-int suffix: ul, uy, us, uL, sz, l, y, s, L
  let at = !cursor;
  if (U32.lt at size) {
    let c0 = peek source size at;
    let next1 = U32.add at 1ul;
    let c1 = peek source size next1;
    if (c0 = 117uy && (c1 = 108uy || c1 = 121uy || c1 = 115uy || c1 = 76uy) && U32.lt next1 size) {
      cursor := U32.add next1 1ul;
    } else if (c0 = 115uy && c1 = 122uy && U32.lt next1 size) {
      cursor := U32.add next1 1ul;
    } else if (c0 = 108uy || c0 = 121uy || c0 = 115uy || c0 = 76uy) {
      cursor := next1;
    }
  };
  !cursor
}

// Check if `source[start..stop)` contains the ASCII substring `tmt:ignore` (length 10).
fn contains_tmt_ignore (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes})
  (start:U32.t{U32.v start <= U32.v size})
  (stop:U32.t{U32.v start <= U32.v stop /\ U32.v stop <= U32.v size}) (#p:perm)
  requires pts_to source #p bytes
  returns found:bool
  ensures pts_to source #p bytes
{
  let mut cursor = start;
  let mut hit = false;
  while (
    let at = !cursor;
    let h = !hit;
    not h && U32.lt at stop && U32.gte (U32.sub stop at) 10ul
  )
  invariant exists* (at:U32.t) (h:bool).
    pts_to cursor at ** pts_to hit h ** pts_to source #p bytes ** pure (
      U32.v start <= U32.v at /\ U32.v at <= U32.v stop)
  decreases (U32.v stop - U32.v !cursor)
  {
    let at = !cursor;
    let b0 = peek source size at;
    let b1 = peek source size (U32.add at 1ul);
    let b2 = peek source size (U32.add at 2ul);
    let b3 = peek source size (U32.add at 3ul);
    let b4 = peek source size (U32.add at 4ul);
    let b5 = peek source size (U32.add at 5ul);
    let b6 = peek source size (U32.add at 6ul);
    let b7 = peek source size (U32.add at 7ul);
    let b8 = peek source size (U32.add at 8ul);
    let b9 = peek source size (U32.add at 9ul);
    if (b0 = 116uy && b1 = 109uy && b2 = 116uy && b3 = 58uy &&
        b4 = 105uy && b5 = 103uy && b6 = 110uy && b7 = 111uy && b8 = 114uy && b9 = 101uy) {
      hit := true;
    };
    cursor := U32.add at 1ul;
  };
  !hit
}
