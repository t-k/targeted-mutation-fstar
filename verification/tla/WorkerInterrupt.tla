--------------------------- MODULE WorkerInterrupt ---------------------------
EXTENDS Naturals, FiniteSets

(*
 * Models two safety/liveness properties for v0.15.1 fixes F and L:
 *   F: A reaped worker's PID/PGID is NEVER sent SIGTERM/SIGKILL by interrupt cleanup,
 *      even if SIGINT/SIGTERM arrives immediately after waitpid() returns done_pid.
 *   L: While a trial is in terminate_pgroup_graceful() waiting on a long --kill-grace,
 *      arriving interrupt immediately clamps the remaining grace window to <= ShortGrace.
 *)

CONSTANTS Workers, LongGrace, ShortGrace, SuppressHook, CollectGroup

VARIABLES
  groups,
  trial,
  slotState,      \* [w \in Workers -> {"running", "reaped_pending", "retired"}]
  pidReused,      \* [w \in Workers -> BOOLEAN]
  interrupted,    \* BOOLEAN
  cleanupDone,    \* BOOLEAN
  signaledReused, \* BOOLEAN (violation flag for F)
  graceRemaining, \* 0..LongGrace (for L)
  graceMode       \* "idle" | "timeout_wait" | "clamped" | "killed"

workerVars == <<slotState, pidReused, interrupted, cleanupDone, signaledReused, graceRemaining, graceMode>>

vars == <<workerVars, trial, groups>>

TypeOK ==
  /\ trial \in {"running", "pending", "hook", "skipped", "lateHook"}
  /\ slotState \in [Workers -> {"running", "reaped_pending", "retired"}]
  /\ pidReused \in [Workers -> BOOLEAN]
  /\ interrupted \in BOOLEAN
  /\ cleanupDone \in BOOLEAN
  /\ signaledReused \in BOOLEAN
  /\ graceRemaining \in 0..LongGrace
  /\ graceMode \in {"idle", "timeout_wait", "clamped", "killed"}

Init ==
  /\ groups = Workers
  /\ trial = "running"
  /\ slotState = [w \in Workers |-> "running"]
  /\ pidReused = [w \in Workers |-> FALSE]
  /\ interrupted = FALSE
  /\ cleanupDone = FALSE
  /\ signaledReused = FALSE
  /\ graceRemaining = 0
  /\ graceMode = "idle"

\* waitpid(-1, WNOHANG) reaps a worker w; before slot retire, PID could be reused by OS.
ReapWorker(w) ==
  /\ ~cleanupDone
  /\ slotState[w] = "running"
  /\ slotState' = [slotState EXCEPT ![w] = "reaped_pending"]
  /\ UNCHANGED <<pidReused, interrupted, cleanupDone, signaledReused, graceRemaining, graceMode>>

\* OS may reuse a reaped PID as soon as waitpid() returned it.
ReuseReapedPid(w) ==
  /\ slotState[w] \in {"reaped_pending", "retired"}
  /\ ~pidReused[w]
  /\ pidReused' = [pidReused EXCEPT ![w] = TRUE]
  /\ UNCHANGED <<slotState, interrupted, cleanupDone, signaledReused, graceRemaining, graceMode>>

\* Fixed F behavior: reaped_pending slot is retired immediately (even if interrupted became TRUE).
RetireReapedWorker(w) ==
  /\ slotState[w] = "reaped_pending"
  /\ slotState' = [slotState EXCEPT ![w] = "retired"]
  /\ UNCHANGED <<pidReused, interrupted, cleanupDone, signaledReused, graceRemaining, graceMode>>

\* Signal arrives at any point.
InterruptArrives ==
  /\ ~interrupted
  /\ interrupted' = TRUE
  /\ UNCHANGED <<slotState, pidReused, cleanupDone, signaledReused, graceRemaining, graceMode>>

\* Interrupt cleanup only runs AFTER any just-reaped slot has been retired (fix F),
\* and only signals slots whose state is still "running".
RunInterruptCleanup ==
  /\ interrupted
  /\ ~cleanupDone
  /\ \A w \in Workers : slotState[w] # "reaped_pending"
  /\ LET targets == {w \in Workers : slotState[w] = "running"} IN
       /\ signaledReused' = (signaledReused \/ (\E w \in targets : pidReused[w]))
       /\ slotState' = [w \in Workers |-> IF w \in targets THEN "retired" ELSE slotState[w]]
  /\ cleanupDone' = TRUE
  /\ UNCHANGED <<pidReused, interrupted, graceRemaining, graceMode>>

\* Fix L: timeout cleanup enters graceful wait with LongGrace.
StartTimeoutGrace ==
  /\ graceMode = "idle"
  /\ graceMode' = "timeout_wait"
  /\ graceRemaining' = LongGrace
  /\ UNCHANGED <<slotState, pidReused, interrupted, cleanupDone, signaledReused>>

\* Fix L: when interrupted during timeout_wait, clamp remaining grace to min(graceRemaining, ShortGrace).
ClampGraceOnInterrupt ==
  /\ graceMode = "timeout_wait"
  /\ interrupted
  /\ graceMode' = "clamped"
  /\ graceRemaining' = IF graceRemaining > ShortGrace THEN ShortGrace ELSE graceRemaining
  /\ UNCHANGED <<slotState, pidReused, interrupted, cleanupDone, signaledReused>>

\* Time tick in grace loop (only when not needing clamp or already clamped).
TickGrace ==
  /\ graceMode \in {"timeout_wait", "clamped"}
  /\ ~(graceMode = "timeout_wait" /\ interrupted)
  /\ IF graceRemaining > 0
       THEN /\ graceRemaining' = graceRemaining - 1
            /\ UNCHANGED graceMode
       ELSE /\ graceMode' = "killed"
            /\ UNCHANGED graceRemaining
  /\ UNCHANGED <<slotState, pidReused, interrupted, cleanupDone, signaledReused>>

Terminated ==
  /\ cleanupDone
  /\ graceMode \in {"idle", "killed"}
  /\ UNCHANGED vars

WorkerNext ==
  \/ \E w \in Workers : ReapWorker(w) \/ ReuseReapedPid(w) \/ RetireReapedWorker(w)
  \/ InterruptArrives
  \/ RunInterruptCleanup
  \/ StartTimeoutGrace
  \/ ClampGraceOnInterrupt
  \/ TickGrace
  \/ Terminated

FailTrial ==
  /\ trial = "running"
  /\ trial' = IF interrupted /\ SuppressHook THEN "skipped" ELSE "pending"
  /\ UNCHANGED workerVars

\* The child inherits the flag at fork. A later signal can still race exec.
ForkHook ==
  /\ trial = "pending"
  /\ trial' = IF interrupted THEN (IF SuppressHook THEN "skipped" ELSE "lateHook") ELSE "hook"
  /\ UNCHANGED workerVars

\* The worker may die with a live command group. Slot retirement includes
\* a group shutdown barrier, also on the interrupt path.
GroupStep ==
  IF CollectGroup THEN groups' = {w \in groups : slotState'[w] # "retired"}
  ELSE UNCHANGED groups
Next == ((WorkerNext /\ UNCHANGED trial) \/ FailTrial \/ ForkHook) /\ GroupStep
NoOrphans == \A w \in Workers : slotState[w] = "retired" => w \notin groups
NoHookAfterInterrupt == trial # "lateHook"

Spec == Init /\ [][Next]_vars

\* Invariant F: Never signal a reused (already-reaped) PID.
NeverSignalReusedPid == ~signaledReused

\* Invariant L: Once clamped by interrupt, remaining grace never exceeds ShortGrace.
ClampedGraceBounded == (graceMode = "clamped") => (graceRemaining <= ShortGrace)

=============================================================================
