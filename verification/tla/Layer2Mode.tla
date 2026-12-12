---- MODULE Layer2Mode ----
EXTENDS FiniteSets
CONSTANT Workers
Modes == {"isolated", "mutant-file"}
Stages == {"idle", "prepared", "running", "done"}
VARIABLES mode, phase, slots, sanity
vars == <<mode, phase, slots, sanity>>
Cwd(w) == IF mode = "isolated" THEN w ELSE "root"
Rel(w) == <<w, "source">>
File(w) == IF mode = "isolated" THEN <<w, Rel(w)>> ELSE <<w, "scratch">>
Context(w) == <<Cwd(w), File(w), Rel(w)>>
Init == /\ mode \in Modes
        /\ phase = "baseline"
        /\ sanity \in BOOLEAN
        /\ slots = [w \in Workers |-> <<"idle", <<>>>>]
Baseline(ok) == /\ phase = "baseline"
                /\ phase' = IF ~ok THEN "failed" ELSE IF sanity THEN "sanity" ELSE "trial"
                /\ UNCHANGED <<mode, slots, sanity>>
Sanity(rejected) == /\ phase = "sanity"
                    /\ phase' = IF rejected THEN "trial" ELSE "failed"
                    /\ UNCHANGED <<mode, slots, sanity>>
Prepare(w) == /\ phase = "trial"
              /\ slots[w][1] = "idle"
              /\ slots' = [slots EXCEPT ![w] = <<"prepared", Context(w)>>]
              /\ UNCHANGED <<mode, phase, sanity>>
Run(w) == /\ slots[w][1] = "prepared"
          /\ slots' = [slots EXCEPT ![w][1] = "running"]
          /\ UNCHANGED <<mode, phase, sanity>>
Finish(w) == /\ slots[w][1] = "running"
             /\ slots' = [slots EXCEPT ![w] = <<"done", <<>>>>]
             /\ UNCHANGED <<mode, phase, sanity>>
Next == (\E ok \in BOOLEAN : Baseline(ok))
        \/ (\E rejected \in BOOLEAN : Sanity(rejected))
        \/ (\E w \in Workers : Prepare(w) \/ Run(w) \/ Finish(w))
Safe == /\ mode \in Modes
        /\ \A w \in Workers :
             /\ slots[w][1] \in Stages
             /\ IF slots[w][1] \in {"prepared", "running"}
                THEN phase = "trial" /\ slots[w][2] = Context(w)
                ELSE slots[w][2] = <<>>
        /\ \A a,b \in Workers :
              (a # b /\ slots[a][1] = "running" /\ slots[b][1] = "running")
                => slots[a][2][2] # slots[b][2][2]
====
