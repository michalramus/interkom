# Mixer, routing and mix engine

Back to the [README](../README.md). Code: `lib/src/Mixer.*`, `lib/src/mix/`, `lib/src/rtp/`.

## Mix engine

`MixEngine` (`lib/src/mix/MixEngine.hpp`) is the server's audio core on one
`RtpDemuxReceiver`. Per source (client microphone): a `JitterBuffer` fed by the
SSRC callback, then an input `DspChain`. Per listener: a `Mixer` of the source
chains it hears, an output `DspChain` (limiter) and an RTP packetiser.

- **API (control thread).** `addSource(clientId, ssrc, jitter, inputDsp)`,
  `removeSource`, `addListener(clientId, endpoint, serverSsrc, outputDsp)`,
  `removeListener`, `applyRouting(routing)`, `updateDsp`, `updateOutputDsp`,
  stats (`getSentPacketCount`, `getUnknownSsrcCount`, `getJitterStats`).
  Layouts are rebuilt from the latest routing on every add/remove/routing, and
  only changed ones are published. A call that would publish to a mixer with no
  free layout slot returns false and changes nothing: retry after a tick.
- **tick() (mix thread).** Pulls every source's DSP chain and jitter buffer
  (heard or not, so no inbox fills and DSP updates settle), then every
  listener's chain, silent or not, and sends one packet per non-silent listener. It never allocates, locks or waits.
- **Silent listeners.** An empty layout (routing `isSilent`, or none of its
  sources added yet) sends nothing; its RTP timestamp keeps advancing, its
  sequence does not. The first packet after silence (and the very first) has the
  RTP marker bit set.
- **Freeing.** The mix thread walks an immutable snapshot (lists of sources and
  listeners) behind one atomic pointer. A change publishes new layouts and a
  new snapshot, then retires what was removed (and the old snapshot) tagged with
  the tick count the mix thread has started. Two seq_cst fences (control after
  publishing, mix thread after counting a tick) make sure every later tick sees
  the change, so a retired item is freed, on the control thread, once that tick
  has finished. `removeSource` unregisters the SSRC before retiring, so the
  receive thread no longer touches the jitter buffer.
- **Packets.** RTP version 2, no padding/extension/CSRC, marker 1 on the first packet after silence, payload type
  `MixEngineConfig::payloadType` (96), sequence from 0, timestamp in samples,
  SSRC = the listener's `serverSsrc`, payload `framesPerChunk` L16 big-endian.

## Routing

`Routing` (`lib/src/mix/Routing.hpp`) computes who hears whom from the
clients (groups and per-group mute/deaf/volume) and the active SEND-TOs.

- A listener hears every other client of each of its groups where the listener
  is not deaf and the source is not muted. A source heard through several
  groups appears once, at the loudest weight.
- SEND-TO: the target client, or every member of the target group, hears the
  sender, even when the sender is muted in its groups (a client with an active
  SEND-TO sends RTP). A direct client target hears it even when deaf; a group
  member who is deaf in that group does not. With
  `exclusive` the sender drops out of all group mixes. A sender never hears
  itself; SEND-TOs from or to clients not in the list are ignored.
- Weights: listener volume percent to Mixer weight in 1/128 units
  (`getWeightFromVolume`): 100% = 128, 50% = 64, saturating at 255 (~199%).
  A client-targeted SEND-TO is heard at 100%, a group-targeted one at the
  listener's volume for that group. Weight 0 drops the source.
- `isSilent(listener)`: empty mix, so the server sends that client no RTP.
  `needsRtpFrom(client)`: somebody hears the client.
- The weights go to the Mixer as they are: its `kUnityWeight` is 128.

## Mixer

`Mixer` (`lib/src/Mixer.hpp`) is an `Input` that sums its inputs into one chunk,
each times its weight over `kUnityWeight` (128 = gain 1.0): `sum(weight * x)`
accumulated in int64, shifted right by 7 with rounding to nearest, then
saturated (never wrapped) to int32; clipping to int16 happens on the way out.
Headroom: 128 full-scale inputs at weight 255 peak near 2^23, far inside int32.
Mixers nest. The server builds one `Mixer` per listener from the [routing](#routing),
so a listener never gets its own signal. `Subtractor` (exact mix-minus: a mixer
of everyone minus the listener's own input) is kept in the library but the server does not use it.

- **Layout.** The list of `Entry {input, weight}` being mixed. An input appears
  at most once, weight is `1..kMaxWeight` (255), at most `kMaxInputs` (128)
  inputs. The layout changes as a whole by publishing a new one; all inputs
  must have the mixer's `frames()`, and a mixer cannot contain itself.
- **Threads.** One control thread calls everything public; the thread that
  pulls the mixer (real time) runs `produce()` and never allocates, frees,
  locks or waits.
- **Published layout pool.** The mixer owns a fixed pool of `kLayouts` = 3
  layout vectors, each reserved to `kMaxInputs`, so a layout change allocates
  nothing. `publish()` / `setWeight()` copy into a free vector, give it the
  next version and expose it through one atomic pointer; each `produce()` loads
  that pointer at the start of its tick and afterwards stores the version it
  used.
- **API (control thread).**
  - `publish(layout)`: publish a copy as the next version. False, nothing
    changed, if the layout has a null input, a duplicate, weight 0, more than
    `kMaxInputs` entries, an input with other `frames()` or the mixer itself, or
    if no pool vector is free.
  - `setWeight(input, weight)`: publish the latest layout with that weight
    changed; 0 removes the input. False on the same grounds (null, absent with
    weight 0, new with the mixer full, no free vector, itself, other frames);
    true without publishing if unchanged.
  - `weight(input)`: weight in the latest published layout (0 if absent),
    whether or not the real-time side mixes with it yet.
  - `canPublish()`: the next `publish()` / `setWeight()` finds a free vector.
  - `synced()`: the real-time side has mixed with the latest published layout,
    so the mix is exactly what `weight()` says.
  - `version()` / `seenVersion()`: version of the latest published layout / of
    the one the real-time side last mixed with (`seenVersion() <= version()`,
    both only grow).
- **"No free vector" is transient.** A vector is free once `seenVersion()` is
  newer than its version; with 3 vectors, two changes can be pending between
  ticks and a third fails until the next tick. Retry after `synced()`.
- **Lifetime rule.** Inputs are not owned. An input left out of the layout
  published as version v may be destroyed (on the control thread) once
  `seenVersion() >= v`, provided nothing else pulls it. The mixer itself is
  destroyed once nothing pulls it any more (for instance its parent's layout
  without it has been seen). A mixer nobody pulls never advances
  `seenVersion()`, so do not wait on it: once it is no longer pulled, its inputs
  may be destroyed with it without `seenVersion()` reaching `version()`.

The tree design (many mixers and subtractors for group talk, fewer operations
per sample) is a plan, not implemented: see
[docs/mix-tree/README.md](mix-tree/README.md) (Polish); the audio-quality
plan is its section 11.

## Server RTP port

`RtpDemuxReceiver` (`lib/src/rtp/RtpDemuxReceiver.hpp`) is the server's one UDP
port for all clients. A receive thread reads each datagram, decodes L16 and
calls the callback registered for its SSRC; packets with an unknown SSRC are
dropped and counted, malformed ones are dropped. `sendTo()` sends from the same socket, so
clients (and their NATs) see one server address and port.
The receiver has 256 stream slots (`2 * Mixer::kMaxInputs`) regardless of the client count.

- **Why no RTP library.** uvgRTP was used until phase 19. Its one-port
  multiplexing handed a lone stream every packet, unknown SSRCs included, and its
  receive thread raced with stream creation. We need only a fixed L16 mono
  payload, so the code is small: `UdpSocket` (`lib/src/rtp/UdpSocket.hpp`), the
  header parse and `RtpPacketizer` (`lib/src/rtp/RtpPacket.hpp`). CSRCs, a header
  extension and padding are skipped on receive, never sent.
- **Threads.** One control thread calls everything public; the thread that
  pulls the mixer (real time) runs `produce()` and never allocates, frees,
  locks or waits.
- **Published layout pool.** The mixer owns a fixed pool of `kLayouts` = 3
  layout vectors, each reserved to `kMaxInputs`, so a layout change allocates
  nothing. `publish()` / `setWeight()` copy into a free vector, give it the
  next version and expose it through one atomic pointer; each `produce()` loads
  that pointer at the start of its tick and afterwards stores the version it
  used.
- **API (control thread).**
  - `publish(layout)`: publish a copy as the next version. False, nothing
    changed, if the layout has a null input, a duplicate, weight 0, more than
    `kMaxInputs` entries, an input with other `frames()` or the mixer itself, or
    if no pool vector is free.
  - `setWeight(input, weight)`: publish the latest layout with that weight
    changed; 0 removes the input. False on the same grounds (null, absent with
    weight 0, new with the mixer full, no free vector, itself, other frames);
    true without publishing if unchanged.
  - `weight(input)`: weight in the latest published layout (0 if absent),
    whether or not the real-time side mixes with it yet.
  - `canPublish()`: the next `publish()` / `setWeight()` finds a free vector.
  - `synced()`: the real-time side has mixed with the latest published layout,
    so the mix is exactly what `weight()` says.
  - `version()` / `seenVersion()`: version of the latest published layout / of
    the one the real-time side last mixed with (`seenVersion() <= version()`,
    both only grow).
- **"No free vector" is transient.** A vector is free once `seenVersion()` is
  newer than its version; with 3 vectors, two changes can be pending between
  ticks and a third fails until the next tick. Retry after `synced()`.
- **Lifetime rule.** Inputs are not owned. An input left out of the layout
  published as version v may be destroyed (on the control thread) once
  `seenVersion() >= v`, provided nothing else pulls it. The mixer itself is
  destroyed once nothing pulls it any more (for instance its parent's layout
  without it has been seen). A mixer nobody pulls never advances
  `seenVersion()`, so do not wait on it: once it is no longer pulled, its inputs
  may be destroyed with it without `seenVersion()` reaching `version()`.

The tree design (many mixers and subtractors for group talk, fewer operations
per sample) is a plan, not implemented: see
[docs/mix-tree/README.md](mix-tree/README.md) (Polish); the audio-quality
plan is its section 11.

## Server RTP port

`RtpDemuxReceiver` (`lib/src/rtp/RtpDemuxReceiver.hpp`) is the server's one UDP
port for all clients. A receive thread reads each datagram, decodes L16 and
calls the callback registered for its SSRC; packets with an unknown SSRC are
dropped and counted, malformed ones are dropped. `sendTo()` sends from the same socket, so
clients (and their NATs) see one server address and port.
The receiver has 256 stream slots (`2 * Mixer::kMaxInputs`) regardless of the client count.

- **Why not uvgRTP multiplexing.** uvgRTP does share one local port between
  several media streams with `RCC_REMOTE_SSRC`, but a spike showed that with
  only one stream installed it hands that stream every packet, unknown SSRCs
  included. Its receive thread also reads the hook map without the lock taken
  by stream creation, so adding clients while packets flow races, and frames
  of unknown SSRCs pile up in an internal queue nobody drains.
- **Threads.** `registerSsrc()` / `unregisterSsrc()` run on the control thread.
  The receive thread scans a fixed slot table with atomics only. A dispatch
  sequence counter is odd while a callback runs; `unregisterSsrc()` deactivates
  the slot and waits out a dispatch in progress, so after it returns the
  callback is never called again and what it captures may be destroyed.
- **Socket.** `RtpReceiveConfig` sets the receive buffer (default 4 MiB, a warning if the OS grants less) and the
  receive thread's real-time priority offset. An IPv6 bind is dual-stack: IPv4 clients work, and `sendTo()`
  maps IPv4 endpoints to `::ffff:a.b.c.d`. Datagrams over 2048 bytes are dropped. `sendTo()` may be
  called from one thread at a time, but not while `stop()` runs. The socket is non-blocking: a send into a
  full buffer is dropped and counted (`getSendDroppedCount()`), so `tick()` never waits.
- **Stop.** The receive loop polls for 20 ms at a time, so it notices `stop()`.
