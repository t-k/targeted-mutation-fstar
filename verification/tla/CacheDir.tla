---- MODULE CacheDir ----
EXTENDS Naturals
VARIABLES cache, pending, phase, measured
vars == <<cache, pending, phase, measured>>
Init == /\ cache \in {"absent", "invalid", "usable"}
        /\ pending \in BOOLEAN
        /\ phase = "start"
        /\ measured = FALSE
Next == /\ UNCHANGED <<cache, pending>>
        /\ CASE phase = "start" ->
                  /\ phase' = IF ~pending THEN "done" ELSE IF cache = "absent" THEN "build" ELSE "inspect"
                  /\ UNCHANGED measured
              [] phase = "inspect" ->
                  /\ phase' = IF cache = "usable" THEN "trial" ELSE "error"
                  /\ UNCHANGED measured
              [] phase = "build" ->
                  /\ phase' \in {"trial", "error"}
                  /\ measured' = (phase' = "trial")
              [] OTHER -> UNCHANGED <<phase, measured>>
Safe == /\ (phase = "trial" => pending /\ (measured \/ cache = "usable"))
        /\ (pending /\ cache = "invalid" => phase \in {"start", "inspect", "error"})
        /\ (~pending => phase \in {"start", "done"})
====
