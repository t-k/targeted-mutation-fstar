module ThresholdDemo
#lang-pulse

open Pulse.Lib.Pervasives
module U32 = FStar.UInt32

// Deliberately weak postcondition: only guarantees boolean return, not exact threshold!
// targeted-mutation-pulse should flag SPEC GAP on U32.gte and 18ul!
let is_adult_weak (age: U32.t) : bool =
  U32.gte age 18ul

// Strong postcondition: F* proof kills any boundary or threshold mutation!
let is_adult_strong (age: U32.t) : b:bool{b <==> U32.v age >= 18} =
  U32.gte age 18ul

// Suppressed mutation via inline ignore directive
let clamped_step (x: U32.t) : U32.t =
  if U32.lt x 10ul then U32.add x 1ul else x // tmt:ignore intentional step
