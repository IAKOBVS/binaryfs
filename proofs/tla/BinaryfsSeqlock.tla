---- MODULE BinaryfsSeqlock ----
\* Model of the packed binaryfs counter publication protocol: ONE atomic word
\* holds (version, counter, value), so a reader loads it once and can never
\* pair a value with another write's seq. The writer bumps the version at
\* every write start and increments the counter (modulo its field) at every
\* publish; neither field carries into the other. A writer may die mid-write:
\* the word keeps the last published value with its counter, so there is no
\* parity to repair and the next write simply continues.
\*
\* The model keeps the fields as record fields and bounds them with
\* MaxCounter/MaxVersion, so TLC explores a finite state space. The counter
\* wraps modulo MaxCounter+1 and the version modulo MaxVersion+1: the real
\* widths (2^24 and 2^8) are just larger instances of the same design.
EXTENDS Naturals

CONSTANTS Values, InitialValue, MaxCounter, MaxVersion

VARIABLES
    \* @type: [version: Int, counter: Int, value: Int];
    packed,     \* the shared word
    \* @type: Str;
    wstate,     \* "idle" or "writing"
    \* @type: Int;
    wval,       \* value being written
    \* @type: Set([version: Int, counter: Int, value: Int]);
    stored,     \* every word packed ever took
    \* @type: Str;
    rpc,        \* reader program counter
    \* @type: [version: Int, counter: Int, value: Int];
    rs,         \* the reader's single load
    \* @type: Set([version: Int, counter: Int, value: Int]);
    accepted    \* words the reader accepted

vars == <<packed, wstate, wval, stored, rpc, rs, accepted>>

Zero == [version |-> 0, counter |-> 0, value |-> InitialValue]

Init ==
    /\ packed = Zero
    /\ wstate = "idle"
    /\ wval = InitialValue
    /\ stored = {Zero}
    /\ rpc = "start"
    /\ rs = Zero
    /\ accepted = {}

\* ---- writer ----

\* New write epoch: only the version changes (it wraps inside its field).
WriteStart(v) ==
    /\ wstate = "idle"
    /\ wval' = v
    /\ packed' = [packed EXCEPT !.version = (@ + 1) % (MaxVersion + 1)]
    /\ stored' = stored \cup {packed'}
    /\ wstate' = "writing"
    /\ UNCHANGED <<rpc, rs, accepted>>

\* Publish: only the counter (wrapping inside its field) and the value change.
WriteFinish ==
    /\ wstate = "writing"
    /\ packed' = [packed EXCEPT !.counter = (@ + 1) % (MaxCounter + 1),
                                  !.value = wval]
    /\ stored' = stored \cup {packed'}
    /\ wstate' = "idle"
    /\ UNCHANGED <<wval, rpc, rs, accepted>>

\* A crash mid-write changes nothing in shared memory: whatever was stored
\* last is a consistent word, so no repair step exists.
WriterDies ==
    /\ wstate = "writing"
    /\ wstate' = "idle"
    /\ UNCHANGED <<packed, wval, stored, rpc, rs, accepted>>

\* ---- reader: ONE load, no retry ----

Read ==
    /\ rpc = "start"
    /\ rs' = packed
    /\ rpc' = "accept"
    /\ UNCHANGED <<packed, wstate, wval, stored, accepted>>

Accept ==
    /\ rpc = "accept"
    /\ accepted' = accepted \cup {rs}
    /\ rpc' = "start"
    /\ UNCHANGED <<packed, wstate, wval, stored, rs>>

Next ==
    \/ \E v \in Values: WriteStart(v)
    \/ WriteFinish
    \/ WriterDies
    \/ Read
    \/ Accept

\* State constraint: keeps the search finite. Every interleaving within the
\* bounds is still explored exhaustively.
Constraint == packed.counter <= MaxCounter /\ packed.version <= MaxVersion

Spec == Init /\ [][Next]_vars

\* ---- invariants ----

TypeOK ==
    /\ packed \in [version: 0 .. MaxVersion, counter: 0 .. MaxCounter,
                   value: Values \cup {InitialValue}]
    /\ wval \in Values \cup {InitialValue}
    /\ wstate \in {"idle", "writing"}
    /\ rpc \in {"start", "accept"}
    /\ rs \in [version: 0 .. MaxVersion, counter: 0 .. MaxCounter,
               value: Values \cup {InitialValue}]
    /\ \A w \in stored \cup accepted:
           w \in [version: 0 .. MaxVersion, counter: 0 .. MaxCounter,
                  value: Values \cup {InitialValue}]

\* The single-word guarantee: every accepted word is a word that was actually
\* stored, so its value and seq always come from the same write - no torn pair
\* is expressible, with or without a concurrent writer or a dead one.
NoTornPair ==
    accepted \subseteq stored

\* A write start and a publish are the only writers of the word, and each
\* changes a disjoint part of it: a stored word's version changes only at a
\* start and its counter only at a publish. Modeled structurally: every word
\* in stored has a counter that is either 0 or one past a word with the same
\* version and counter - 1 ... (kept implicit; the field isolation itself is
\* proved exhaustively over the bit vectors by the CBMC pack harness).

====
