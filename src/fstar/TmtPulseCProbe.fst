module TmtPulseCProbe
#lang-pulse

open Pulse.Lib.Pervasives
open Pulse.Lib.Array
module U8 = FStar.UInt8
module U32 = FStar.UInt32
module Size = FStar.SizeT
module Seq = FStar.Seq
module T = TmtPulseTypes
module L = TmtPulseLexer

fn emit_c_site
  (out_spans:array T.span) (#spans:FStar.Ghost.erased (Seq.seq T.span))
  (out_ops:array U8.t) (#ops:FStar.Ghost.erased (Seq.seq U8.t))
  (capacity:U32.t{U32.v capacity == Seq.length spans /\ U32.v capacity == Seq.length ops})
  (count_ref:ref U32.t) (#cur:FStar.Ghost.erased U32.t)
  (sp:T.span) (op_code:U8.t)
  requires pts_to out_spans spans ** pts_to out_ops ops ** pts_to count_ref cur **
           pure (U32.v cur <= U32.v capacity)
  returns _:unit
  ensures exists* (spans':Seq.seq T.span) (ops':Seq.seq U8.t) (n':U32.t).
    pts_to out_spans spans' ** pts_to out_ops ops' ** pts_to count_ref n' **
    pure (Seq.length spans' == U32.v capacity /\ Seq.length ops' == U32.v capacity /\
          U32.v n' <= U32.v capacity)
{
  pts_to_len out_spans;
  pts_to_len out_ops;
  let n = !count_ref;
  if (U32.lt n capacity) {
    out_spans.(Size.uint32_to_sizet n) <- sp;
    out_ops.(Size.uint32_to_sizet n) <- op_code;
    count_ref := U32.add n 1ul;
  }
}

// Verified C comparison site scanner for Layer 2 KaRaMeL-extracted C instrumentation.
// Finds `<`, `<=`, `>`, `>=`, `==`, `!=` inside C function bodies (brace_depth > 0),
// safely skipping comments, strings, char literals, preprocessor lines, `->`, `<<`, `>>`.
fn scan_c_comparisons
  (source:array U8.t) (#bytes:FStar.Ghost.erased (Seq.seq U8.t))
  (size:U32.t{U32.v size == Seq.length bytes /\ U32.v size <= 16777216})
  (out_spans:array T.span) (#spans:FStar.Ghost.erased (Seq.seq T.span))
  (out_ops:array U8.t) (#ops:FStar.Ghost.erased (Seq.seq U8.t))
  (capacity:U32.t{U32.v capacity == Seq.length spans /\ U32.v capacity == Seq.length ops})
  (#p:perm)
  requires pts_to source #p bytes ** pts_to out_spans spans ** pts_to out_ops ops
  returns count:U32.t
  ensures exists* (spans':Seq.seq T.span) (ops':Seq.seq U8.t).
    pts_to source #p bytes ** pts_to out_spans spans' ** pts_to out_ops ops' **
    pure (Seq.length spans' == U32.v capacity /\ Seq.length ops' == U32.v capacity /\
          U32.v count <= U32.v capacity)
{
  pts_to_len out_spans;
  pts_to_len out_ops;
  let mut cursor : U32.t = 0ul;
  let mut line : U32.t = 1ul;
  let mut line_start : U32.t = 0ul;
  let mut brace_depth : U32.t = 0ul;
  let mut count_ref : U32.t = 0ul;

  while (U32.lt !cursor size)
  invariant exists* (at:U32.t) (ln:U32.t) (ls:U32.t) (bd:U32.t) (cnt:U32.t)
                    (sp_s:Seq.seq T.span) (op_s:Seq.seq U8.t).
    pts_to cursor at ** pts_to line ln ** pts_to line_start ls **
    pts_to brace_depth bd ** pts_to count_ref cnt **
    pts_to source #p bytes ** pts_to out_spans sp_s ** pts_to out_ops op_s **
    pure (U32.v at <= U32.v size /\ U32.v ls <= U32.v at /\
          U32.v ln <= U32.v at + 1 /\
          U32.v cnt <= U32.v capacity /\
          Seq.length sp_s == U32.v capacity /\ Seq.length op_s == U32.v capacity)
  decreases (U32.v size - U32.v !cursor)
  {
    let at = !cursor;
    let c0 = L.peek source size at;
    let next1 = U32.add at 1ul;
    let c1 = L.peek source size next1;
    let ln = !line;
    let ls = !line_start;
    let col = U32.add (U32.sub at ls) 1ul;

    if (c0 = 10uy) {
      line := U32.add ln 1ul;
      line_start := next1;
      cursor := next1;
    } else if (c0 = 35uy) {
      // Preprocessor directive `#include <...>` / `#define ...` -> skip line
      let stop = L.skip_line_comment source size next1;
      cursor := stop;
    } else if (c0 = 47uy && c1 = 47uy && U32.lt next1 size) {
      let stop = L.skip_line_comment source size (U32.add at 2ul);
      cursor := stop;
    } else if (c0 = 47uy && c1 = 42uy && U32.lt next1 size) {
      let stop = L.skip_c_block_comment source size (U32.add at 2ul);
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
      let stop = L.skip_string_literal source size next1;
      cursor := stop;
    } else if (c0 = 39uy) {
      let stop = L.try_skip_char_literal source size at;
      if (U32.gt stop at) { cursor := stop; } else { cursor := next1; }
    } else if (c0 = 123uy) {
      let bd = !brace_depth;
      if (U32.lt bd 1000000ul) { brace_depth := U32.add bd 1ul; };
      cursor := next1;
    } else if (c0 = 125uy) {
      let bd = !brace_depth;
      if (U32.gt bd 0ul) { brace_depth := U32.sub bd 1ul; };
      cursor := next1;
    } else if (c0 = 45uy && c1 = 62uy && U32.lt next1 size) {
      // '->' pointer deref
      cursor := U32.add at 2ul;
    } else if (c0 = 60uy && c1 = 60uy && U32.lt next1 size) {
      // '<<' shift
      cursor := U32.add at 2ul;
    } else if (c0 = 62uy && c1 = 62uy && U32.lt next1 size) {
      // '>>' shift
      cursor := U32.add at 2ul;
    } else if (U32.gt !brace_depth 0ul && (c0 = 60uy || c0 = 62uy || (c0 = 61uy && c1 = 61uy) || (c0 = 33uy && c1 = 61uy))) {
      let op_len : U32.t =
        if ((c0 = 60uy || c0 = 62uy) && c1 = 61uy && U32.lt next1 size) { 2ul }
        else if ((c0 = 61uy || c0 = 33uy) && c1 = 61uy && U32.lt next1 size) { 2ul }
        else { 1ul };
      let op_code : U8.t =
        if (c0 = 60uy && op_len = 1ul) { 1uy }
        else if (c0 = 60uy && op_len = 2ul) { 2uy }
        else if (c0 = 62uy && op_len = 1ul) { 3uy }
        else if (c0 = 62uy && op_len = 2ul) { 4uy }
        else if (c0 = 61uy) { 5uy }
        else { 6uy };
      let sp : T.span = { first = at; last = U32.add at op_len; line = ln; col = col };
      emit_c_site out_spans out_ops capacity count_ref sp op_code;
      cursor := U32.add at op_len;
    } else {
      cursor := next1;
    }
  };
  !count_ref
}
