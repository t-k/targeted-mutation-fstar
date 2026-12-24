------------------------------- MODULE ExitGate -------------------------------
EXTENDS Naturals

(*
 * How `analyze` chooses its exit code while a signal can arrive at any moment and
 * workers can fail to write their checkpoint record. Reading the checkpoint or resetting its
 * stale records can already fail before the baseline. "Baseline" also covers the --baseline file.
 *
 * Bug selects a deliberately broken variant that the negative configurations must catch:
 *   "early_return"  a failed baseline returns 1 without looking at the signal
 *   "stale_exit"    the process exits with the code computed for the report
 *   "last_write"    each checkpoint append overwrites the failure of an earlier one
 *   "early_check"   the signal is read before the final cleanup instead of after it
 *   "silent"        a failed baseline ends the run without a report
 *)

CONSTANTS Workers, Bug

VARIABLES
  phase,       \* "baseline" | "trials" | "decide" | "cleanup" | "exit" | "done"
  signal,      \* a signal has arrived
  late,        \* the signal arrived after the report was fixed
  pending,     \* workers that have not finished
  lost,        \* history: some checkpoint record was lost
  writeFailed, \* the flag that the program keeps
  baselineBad, \* history: the baseline failed
  incomplete, gap,
  json, exit,  \* 0 = not yet written, otherwise 1 + code
  early        \* the exit code as it was before the cleanup

vars == <<phase, signal, late, pending, lost, writeFailed, baselineBad, incomplete, gap, json, exit, early>>

Code(sig, tool, inc, g) ==
  IF sig THEN 143 ELSE IF tool THEN 1 ELSE IF inc THEN 3 ELSE IF g THEN 2 ELSE 0

Init ==
  /\ phase = "baseline"
  /\ signal = FALSE /\ late = FALSE
  /\ pending = Workers
  /\ lost \in BOOLEAN /\ writeFailed = lost \* reading or resetting the checkpoint failed
  /\ baselineBad = FALSE
  /\ incomplete \in BOOLEAN /\ gap \in BOOLEAN
  /\ json = 0 /\ exit = 0 /\ early = 0

SignalArrives ==
  /\ phase # "done" /\ ~signal
  /\ signal' = TRUE
  /\ late' = (json # 0)
  /\ UNCHANGED <<phase, pending, lost, writeFailed, baselineBad, incomplete, gap, json, exit, early>>

Baseline ==
  /\ phase = "baseline"
  /\ \/ phase' = "trials" /\ UNCHANGED baselineBad
     \/ phase' = "decide" /\ baselineBad' = TRUE
  /\ UNCHANGED <<signal, late, pending, lost, writeFailed, incomplete, gap, json, exit, early>>

Trial(w) ==
  /\ phase = "trials" /\ w \in pending
  /\ pending' = pending \ {w}
  /\ \E failed \in BOOLEAN :
       /\ lost' = (lost \/ failed)
       /\ writeFailed' = IF Bug = "last_write" THEN failed ELSE writeFailed \/ failed
  /\ UNCHANGED <<phase, signal, late, baselineBad, incomplete, gap, json, exit, early>>

TrialsEnd ==
  /\ phase = "trials" /\ (pending = {} \/ signal)
  /\ phase' = "decide"
  /\ UNCHANGED <<signal, late, pending, lost, writeFailed, baselineBad, incomplete, gap, json, exit, early>>

Tool == baselineBad \/ writeFailed

Report ==
  /\ phase = "decide"
  /\ json' = IF Bug = "silent" /\ baselineBad THEN 0 ELSE 1 + Code(signal, Tool, incomplete, gap)
  /\ phase' = "cleanup"
  /\ UNCHANGED <<signal, late, pending, lost, writeFailed, baselineBad, incomplete, gap, exit, early>>

Cleanup ==
  /\ phase = "cleanup"
  /\ early' = 1 + Code(signal, Tool, incomplete, gap)
  /\ phase' = "exit"
  /\ UNCHANGED <<signal, late, pending, lost, writeFailed, baselineBad, incomplete, gap, json, exit>>

Exit ==
  /\ phase = "exit"
  /\ exit' = IF Bug = "early_return" /\ baselineBad THEN 1 + 1
             ELSE IF Bug = "stale_exit" THEN json
             ELSE IF Bug = "early_check" THEN early
             ELSE 1 + Code(signal, Tool, incomplete, gap)
  /\ phase' = "done"
  /\ UNCHANGED <<signal, late, pending, lost, writeFailed, baselineBad, incomplete, gap, json, early>>

Next == SignalArrives \/ Baseline \/ (\E w \in Workers : Trial(w)) \/ TrialsEnd \/ Report \/ Cleanup \/ Exit
        \/ (phase = "done" /\ UNCHANGED vars)

Spec == Init /\ [][Next]_vars /\ WF_vars(Baseline \/ TrialsEnd \/ Report \/ Cleanup \/ Exit \/ \E w \in Workers : Trial(w))

\* The exit code follows 128+signal > 1 > 3 > 2 > 0 for everything that really happened.
Precedence == phase = "done" => exit = 1 + Code(signal, baselineBad \/ lost, incomplete, gap)

\* The report names the same code, unless a signal arrived after it was fixed.
ReportAgrees == (phase = "done" /\ ~late) => json = exit

Terminates == <>(phase = "done")
=============================================================================
