# binaryfs packed counter - TLA+ model

Out-of-tree model of the binaryfs counter publication protocol. It does not
touch the C source; it checks the *design*:

- one atomic word `packed = (seq << 32) | value`, where
  `seq = (version << 24) | counter`;
- writer: the version is bumped at every write start (wrapping inside its
  8-bit field) and the counter is incremented at every publish (wrapping
  inside its 24-bit field), with the value stored in the same word; neither
  field carries into the other;
- writer death mid-write leaves a consistent word (the last published value
  with its counter): there is no parity to repair, so no repair step exists
  and the next write simply continues;
- reader: ONE load of the word; it accepts exactly what it loaded, with no
  retry loop and no second load.

Invariants checked:

- `TypeOK`
- `NoTornPair` - every accepted word is a word that was actually stored
  (`accepted \subseteq stored`): value and seq always come from the same
  write, with or without a concurrent writer and after a writer death.

## Run

```sh
tlc -workers 6 -config BinaryfsSeqlock.cfg BinaryfsSeqlock.tla
tlc -workers 6 -config BinaryfsSeqlock-deep.cfg BinaryfsSeqlock.tla
```

`Values = {1, 2}` is enough to expose a mixed pair; run TLC from a scratch
copy of this directory (TLC writes a `states/` directory).

## Bounded search

The model bounds the fields with `MaxCounter`/`MaxVersion`, so TLC explores a
finite state space; the counter wraps modulo `MaxCounter + 1` and the
version modulo `MaxVersion + 1`, which exercises both wrap behaviours at
small widths (the real widths are 2^24 and 2^8 - just larger instances of the
same design). Every interleaving within the bounds is explored exhaustively.

Result with `MaxCounter = 2`, `MaxVersion = 1` (the `.cfg` checked in here):

```
107585149 states generated, 35861716 distinct states found, 0 states left on queue.
Model checking completed. No error has been found.
Finished in 02min 11s
```

What this proves: `TypeOK` and `NoTornPair` hold for all executions within
the bounds (a bounded-model-check result). The field isolation itself is
proved exhaustively over the bit vectors by the CBMC pack harness
([`../cbmc/bfs_pack_harness.c`](../cbmc/bfs_pack_harness.c)).
