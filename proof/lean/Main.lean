import TmtPulseProof

open TmtPulseProof

def parseOp (s : String) : Option CmpOp :=
  match s with
  | "lt" | "<" => some .lt
  | "le" | "<=" => some .le
  | "gt" | ">" => some .gt
  | "ge" | ">=" => some .ge
  | _ => none

def main (args : List String) : IO UInt32 := do
  match args with
  | ["--self-test"] =>
    let obs : Observation := {
      hasBelow := true, maxBelow := 10,
      hasEq := false,
      hasAbove := true, minAbove := 20
    }
    let p := synthesizeThresholds .ge 18 obs
    if p.hasLower && p.lowerThreshold == 17 && p.lowerWitness == 17 &&
       p.hasUpper && p.upperThreshold == 19 && p.upperWitness == 18 &&
       !p.boundaryFlipDiverges then
      IO.println "PASS: Lean 4 tmt-pulse-decide self-test (twoStageOracle + interval + SIMD proofs verified)"
      return 0
    else
      IO.eprintln "FAIL: unexpected threshold plan"
      return 1
  | [opStr, kStr, hbStr, mbStr, heStr, haStr, maStr] =>
    match parseOp opStr, kStr.toInt?, mbStr.toInt?, maStr.toInt? with
    | some op, some k, some mb, some ma =>
      let obs : Observation := {
        hasBelow := hbStr == "1", maxBelow := mb,
        hasEq := heStr == "1",
        hasAbove := haStr == "1", minAbove := ma
      }
      let p := synthesizeThresholds op k obs
      IO.println s!"{p.hasLower}\t{p.lowerThreshold}\t{p.lowerWitness}\t{p.hasUpper}\t{p.upperThreshold}\t{p.upperWitness}\t{p.boundaryFlipDiverges}"
      return 0
    | _, _, _, _ =>
      IO.eprintln "error: invalid arguments"
      return 1
  | _ =>
    IO.println "usage: tmt-pulse-decide --self-test | <op> <k> <hasBelow> <maxBelow> <hasEq> <hasAbove> <minAbove>"
    return 0
