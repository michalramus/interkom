# Jitter buffer

Back to the [README](../README.md). Code: `lib/src/jitter/`.

`JitterBuffer` turns packets that arrive whenever the network delivers them
into exactly one chunk per `pull()`, on time, forever. `add()` runs on the RTP
receive thread and only copies into a lock-free SPSC inbox; `pull()` runs on
the consumer (the speaker callback, or the server's mixing thread), never waits
and never allocates. One stream (one SSRC) per buffer. Terms: **D** is the
queued depth in samples, **T** the target depth in chunks, **f** =
`framesPerChunk`, a **pull** is one chunk of wall time, a **slot** is the
timeline interval of one chunk.

## Timeline and playout

- Packets wait in a min-heap on the timestamp (wrap-aware: 32-bit RTP
  timestamps are compared by signed distance). A full store drops the new
  packet (`dropped`). Duplicates (queued, or a slot already played with real
  audio, `kHistory` = 64 slots back) are ignored.
- The cursor is sample-granular, not chunk-granular. A normal pull consumes `f`
  samples from the cursor and plays `f`. To change D by one sample it consumes
  `f - 1` (one sample repeated, D + 1) or `f + 1` (one sample skipped, D - 1).
  That is the only lever: no resampling, no bulk drops.
- `Playout::assemble` puts the repeat or skip where the signal changes slowest:
  the first pair `(i, i+1)` with the smallest `|in[i+1] - in[i]|` (not the
  smallest amplitude: a sine changes slowest at its peaks).
- No PLC. A slot with no complete packet plays silence (counted as `concealed`;
  the name is historical, nothing is concealed). A slot is real only if every
  sample of it came from its own packet.
- D = the run of queued chunks that starts at the cursor's slot and has no hole,
  times `f`, minus the samples the cursor already played of its own chunk
  (0 when the cursor's own slot is missing). Packets behind the cursor are thrown
  away. A packet that arrives after its slot started is **late**: discarded
  (or, for the partly played current slot, still played) and counted.

## Policy: levels

T is one of `depthLevelsChunks`. Grow and shrink may jump several levels at
once. Both use one rule: the level is the smallest `P` in the list with
`P >= jitterChunks + margin(P)`, where `margin(P)` is 0 for `P < 10` and
`shrinkMarginChunks` from 10 on (`marginFromChunks`). Because grow and
shrink share it, a grow never lands higher than a shrink would allow.

- **Grow.** More than `growLateEvents` late events within one tumbling window
  of `growWindowMs` raise the level. Consecutive late slots are one event, so a
  single spike that delays a whole run of packets does not grow alone. A run
  counts as `1 + floor((length - 1) / growLateRunChunks)` events, so lasting
  starvation (every slot late) still grows.
  - The lateness **L** of a late packet is how many chunks its slot is behind
    the cursor's slot when it arrives, rounded up (1 for the partly played
    cursor slot). The L of an event is the largest L of its run; each extra
    event of a long run gets the run's current L.
  - The window keeps the `growLateEvents + 1` largest event L values. On grow,
    L is the (X + 1)-th largest (X = `growLateEvents`, at most 64) and the new
    level is `max(level + 1, levelFor(T + L))`, capped at the top level.
  - The buffer then inserts `ceil((T * f - D) / f)` pulls of silence: the
    cursor waits while packets keep arriving, so D reaches the new T at once.
    That silence is not a loss.
- **Shrink.** minD is the smallest D over a window of `shrinkHoldMs`, measured
  to the newest queued packet, so lost packets do not lower it. The queue is
  followed only across holes of at most 8 missing slots (`maxHoleChunks`); a
  stray packet beyond a longer gap is not counted until the stream reaches it. A dip of the contiguous
  D behind a hole counts only if that slot then played real audio
  (reordering), not if its packet was lost. At the window end, if at most
  `shrinkAllowedLost` slots were lost (played without their own packet), the
  jitter is `T - floor(minD / f)` and the level becomes `levelFor(jitter)` when
  that is lower than the current one, in a single shrink. The regulator then
  works D down to the new T. The window restarts at its end and on every level
  change.
- No pumping by design: right after a grow minD is about T minus the jitter, so
  the shrink rule lands on the same level and refuses to go lower until the
  jitter really went away.
- Level changes also restart the late counter. Idle or a new stream returns to
  `startLevel`.

## Drift regulator

`est` is an exponential average of D (time constant `depthSmoothingPulls`).
With `err = est - T * f`, while `|err| > adjustDeadbandSamples` the pull
consumes `f + 1` (skip, `err > 0`) or `f - 1` (repeat, `err < 0`), at most once
per `adjustEveryPulls` pulls, and `est` moves by one sample for each. Nothing
happens while D is 0. The same mechanism brings D down after a shrink and
absorbs sender clock drift: at the defaults it corrects up to 1 / (2 * f) =
12 500 ppm. `est` is set to D after silence insertion and at start.

## Restart and anchoring

- A packet further than `resyncChunks` from the stream (the cursor once
  running, the newest packet while anchoring) means the sender restarted or
  jumped: the old stream is given up (store and policy reset, level back to
  `startLevel`). `resyncChunks` slots missing in a row mean the sender stopped:
  also a restart (idle).
- A marked first packet that arrives behind its successor is rare; the gap then counts as loss.
- Anchoring: whatever piled up before the first pull is not jitter. The cursor
  starts at `newest - T * f` and anything older is flushed, so a slow start
  costs no latency.

## Stats line

`JitterBuffer::Stats`, printed by `operator<<` once per `statsInterval`:

    rx N, late N, concealed N, dropped N, grows N, shrinks N, depth N, smoothed N, target N, repeats N, skips N, inserted N, minDepth N, lost N, lateChunks N, lateRun N

| Field | Meaning |
|---|---|
| `rx` | packets received (taken from the inbox) |
| `late` | packets that arrived after their slot started (cumulative; slots, not events) |
| `concealed` | slots not played wholly from their packet, all or part silence (losses, cumulative; no PLC) |
| `dropped` | packets lost to a full inbox or store (cumulative) |
| `grows` / `shrinks` | times the level went up / down |
| `depth` | packets queued in the store after the last pull, chunks |
| `smoothed` | smoothed D (est), samples; compare with `target * framesPerChunk` |
| `target` | T, chunks; the start level's T while idle |
| `repeats` / `skips` | single-sample corrections: one sample played twice (D + 1) / skipped (D - 1) |
| `inserted` | pulls of silence inserted after a grow (not losses) |
| `minDepth` | TEMP: smallest D of the last finished shrink window, samples |
| `lost` | TEMP: lost slots in the last finished shrink window |
| `lateChunks` | TEMP: the lateness in chunks that sized the last grow |
| `lateRun` | TEMP: longest run of consecutive late slots in the last finished grow window |

When the stream is idle or has just restarted, depth and smoothed are 0 and
target is the start level's T.
