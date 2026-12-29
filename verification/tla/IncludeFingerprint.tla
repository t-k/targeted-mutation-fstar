---- MODULE IncludeFingerprint ----
EXTENDS Naturals
CONSTANT MarkMissing
VARIABLES present, saved, reused

\* Both a missing directory and an empty one contribute no module files.
Fingerprint == IF MarkMissing /\ ~present THEN {"missing"} ELSE {}
Init == /\ present = FALSE /\ saved = Fingerprint /\ reused = FALSE
Create == /\ ~present /\ present' = TRUE /\ UNCHANGED <<saved, reused>>
Resume == /\ present /\ reused' = (saved = Fingerprint) /\ UNCHANGED <<present, saved>>
Next == Create \/ Resume
NoStaleReuse == present => ~reused
====
