---- MODULE CheckpointDrift ----
EXTENDS Naturals
CONSTANTS Rollback, CheckInterrupt, GuardPublish
VARIABLES phase, changed, interrupted, rows, published, tainted
Init == /\ phase = "running" /\ changed = FALSE /\ interrupted = FALSE
        /\ rows = {"previous"} /\ published = FALSE /\ tainted = FALSE
Edit == /\ phase = "running" /\ ~changed /\ changed' = TRUE
        /\ UNCHANGED <<phase, interrupted, rows, published, tainted>>
Append == /\ phase = "running" /\ rows = {"previous"}
          /\ rows' = rows \cup {"current"}
          /\ UNCHANGED <<phase, changed, interrupted, published, tainted>>
Finish == /\ phase = "running" /\ phase' = "checking"
          /\ interrupted' \in BOOLEAN
          /\ UNCHANGED <<rows, changed, published, tainted>>
Validate == /\ phase = "checking" /\ phase' = "finished"
            /\ tainted' = changed
            /\ LET drift == changed /\ (~interrupted \/ CheckInterrupt) IN
                 /\ rows' = IF drift /\ Rollback THEN {"previous"} ELSE rows
                 /\ published' = (~interrupted /\ (~GuardPublish \/ ~drift))
            /\ UNCHANGED <<changed, interrupted>>
Restore == /\ phase = "finished" /\ phase' = "resumed" /\ changed' = FALSE
           /\ UNCHANGED <<rows, published, tainted, interrupted>>
Next == Edit \/ Append \/ Finish \/ Validate \/ Restore
KeepPrevious == "previous" \in rows
SafeResume == (phase = "resumed" /\ tainted) => "current" \notin rows
SafePublish == tainted => ~published
====
