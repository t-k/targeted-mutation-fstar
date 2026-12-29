---- MODULE BaselinePublish ----
CONSTANTS Exclusive, Recheck, Serialize, StableLock
Writers == {"A", "B"}
Temp(w) == IF Exclusive THEN w ELSE "A"
VARIABLES phase, contents, published, alias, checkedAlias, owner, committed, inode

Init == /\ alias = FALSE
        /\ phase = [w \in Writers |-> "new"]
        /\ contents = [w \in Writers |-> {}]
        /\ checkedAlias = [w \in Writers |-> FALSE]
        /\ published = {}
        /\ committed = {}
        /\ inode = "old"
        /\ owner = [id \in {"old", "new"} |-> "none"]

Read(w) == /\ phase[w] = "new"
           /\ (~Serialize \/ owner[inode] = "none")
           /\ owner' = IF Serialize THEN [owner EXCEPT ![inode] = w] ELSE owner
           /\ phase' = [phase EXCEPT ![w] = "ready"]
           /\ contents' = [contents EXCEPT ![Temp(w)] = published \cup {w}]
           /\ UNCHANGED <<published, committed, alias, checkedAlias, inode>>

Check(w) == /\ phase[w] = "ready"
            /\ (~Recheck \/ ~alias)
            /\ phase' = [phase EXCEPT ![w] = "checked"]
            /\ checkedAlias' = [checkedAlias EXCEPT ![w] = alias]
            /\ UNCHANGED <<published, committed, contents, alias, owner, inode>>

\* An external link may appear even after Check. Atomic replacement removes
\* the destination entry without writing through that link. Only cooperation
\* between publishers is guaranteed by the lock.
Rename(w) == /\ phase[w] = "checked"
             /\ phase' = [phase EXCEPT ![w] = "done"]
             /\ published' = contents[Temp(w)]
             /\ committed' = committed \cup {w}
             /\ contents' = [contents EXCEPT ![Temp(w)] = {}]
             /\ alias' = FALSE
             /\ owner' = [id \in {"old", "new"} |-> IF owner[id] = w THEN "none" ELSE owner[id]]
             /\ UNCHANGED <<checkedAlias, inode>>

Link == /\ ~alias
        /\ alias' = TRUE
        /\ UNCHANGED <<phase, contents, published, committed, owner, checkedAlias, inode>>

ReplaceLock == /\ ~StableLock
               /\ inode = "old"
               /\ inode' = "new"
               /\ UNCHANGED <<phase, contents, published, committed, owner, alias, checkedAlias>>

Next == ReplaceLock \/ Link \/ (\E w \in Writers : Read(w) \/ Check(w) \/ Rename(w))
NoKnownCollision == \A w \in committed : ~checkedAlias[w]
Complete == published = committed
====
