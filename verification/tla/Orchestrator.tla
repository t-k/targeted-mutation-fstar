---------------------------- MODULE Orchestrator ----------------------------
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
  Candidates,   \* Finite set of mutant candidate IDs
  Workers,      \* Finite set of worker IDs
  MaxCrashes    \* Bound on crash/resume restarts for model checking

VARIABLES
  baselineReady,    \* TRUE once baseline .checked cache is built
  sourceTreeDirty,  \* Must ALWAYS remain FALSE
  workerState,      \* worker -> "idle" | "running" | "timed_out"
  workerCand,       \* worker -> candidate ID or 0
  activePgroups,    \* set of worker IDs with live child process groups
  checkpoint,       \* function candidate -> "none" | "proof_killed" | "spec_gap" | "survived" | "timeout"
  results,          \* final reported results
  crashes           \* number of simulated crashes/resumes

vars == <<baselineReady, sourceTreeDirty, workerState, workerCand, activePgroups, checkpoint, results, crashes>>

Outcomes == {"proof_killed", "spec_gap", "survived", "timeout"}

Init ==
  /\ baselineReady = FALSE
  /\ sourceTreeDirty = FALSE
  /\ workerState = [w \in Workers |-> "idle"]
  /\ workerCand = [w \in Workers |-> 0]
  /\ activePgroups = {}
  /\ checkpoint = [c \in Candidates |-> "none"]
  /\ results = [c \in Candidates |-> "none"]
  /\ crashes = 0

BuildBaseline ==
  /\ ~baselineReady
  /\ baselineReady' = TRUE
  /\ UNCHANGED <<sourceTreeDirty, workerState, workerCand, activePgroups, checkpoint, results, crashes>>

ClaimCandidate(w, c) ==
  /\ baselineReady
  /\ workerState[w] = "idle"
  /\ checkpoint[c] = "none"
  /\ \A w2 \in Workers : workerCand[w2] /= c
  /\ workerState' = [workerState EXCEPT ![w] = "running"]
  /\ workerCand' = [workerCand EXCEPT ![w] = c]
  /\ activePgroups' = activePgroups \cup {w}
  /\ UNCHANGED <<baselineReady, sourceTreeDirty, checkpoint, results, crashes>>

FinishCandidate(w, outcome) ==
  /\ workerState[w] = "running"
  /\ outcome \in {"proof_killed", "spec_gap", "survived"}
  /\ LET c == workerCand[w] IN
     /\ checkpoint' = [checkpoint EXCEPT ![c] = outcome]
     /\ results' = [results EXCEPT ![c] = outcome]
  /\ workerState' = [workerState EXCEPT ![w] = "idle"]
  /\ workerCand' = [workerCand EXCEPT ![w] = 0]
  /\ activePgroups' = activePgroups \ {w}
  /\ UNCHANGED <<baselineReady, sourceTreeDirty, crashes>>

TriggerTimeout(w) ==
  /\ workerState[w] = "running"
  /\ workerState' = [workerState EXCEPT ![w] = "timed_out"]
  /\ UNCHANGED <<baselineReady, sourceTreeDirty, workerCand, activePgroups, checkpoint, results, crashes>>

KillTimedOutPgroup(w) ==
  /\ workerState[w] = "timed_out"
  /\ LET c == workerCand[w] IN
     /\ checkpoint' = [checkpoint EXCEPT ![c] = "timeout"]
     /\ results' = [results EXCEPT ![c] = "timeout"]
  /\ workerState' = [workerState EXCEPT ![w] = "idle"]
  /\ workerCand' = [workerCand EXCEPT ![w] = 0]
  /\ activePgroups' = activePgroups \ {w}
  /\ UNCHANGED <<baselineReady, sourceTreeDirty, crashes>>

CrashAndResume ==
  /\ crashes < MaxCrashes
  /\ baselineReady
  /\ \E w \in Workers : workerState[w] /= "idle"
  /\ workerState' = [w \in Workers |-> "idle"]
  /\ workerCand' = [w \in Workers |-> 0]
  /\ activePgroups' = {}
  /\ results' = checkpoint
  /\ crashes' = crashes + 1
  /\ UNCHANGED <<baselineReady, sourceTreeDirty, checkpoint>>

Done ==
  /\ \A c \in Candidates : checkpoint[c] /= "none"
  /\ \A w \in Workers : workerState[w] = "idle"
  /\ activePgroups = {}
  /\ UNCHANGED vars

Next ==
  \/ BuildBaseline
  \/ \E w \in Workers, c \in Candidates : ClaimCandidate(w, c)
  \/ \E w \in Workers, o \in {"proof_killed", "spec_gap", "survived"} : FinishCandidate(w, o)
  \/ \E w \in Workers : TriggerTimeout(w)
  \/ \E w \in Workers : KillTimedOutPgroup(w)
  \/ CrashAndResume
  \/ Done

Spec == Init /\ [][Next]_vars

\* Safety invariants
SourceTreeNeverModified == ~sourceTreeDirty

NoDuplicateInFlight ==
  \A w1, w2 \in Workers :
    (w1 /= w2 /\ workerCand[w1] /= 0) => workerCand[w1] /= workerCand[w2]

NoOrphanPgroupsWhenIdle ==
  \A w \in Workers : workerState[w] = "idle" => w \notin activePgroups

CheckpointMatchesResults ==
  \A c \in Candidates : results[c] = checkpoint[c]

NoReexecutionOfCheckpointed ==
  \A w \in Workers : workerCand[w] /= 0 => checkpoint[workerCand[w]] = "none"

=============================================================================
