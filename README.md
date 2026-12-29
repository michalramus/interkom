# interkom

Intercom over RTP: clients (beltpacks) send their mic to a server, which sends
each of them a mix of everyone else.

## Building

```sh
cmake --preset debug
cmake --build --preset debug
```

uvgRTP (v4.0.1, without Crypto++) is fetched and built by CMake on the first
configure; an installed copy found by `find_package(uvgrtp)` is used instead.
`interkom-server` needs no audio device and is always built; `interkom-client-cli`
is only built when an audio backend (CoreAudio on macOS, PulseAudio elsewhere)
is found.

## Running

```sh
interkom-server --config <file>
interkom-server --check-config <file>
interkom-client-cli --config <file>
interkom-client-cli --check-config <file>
```

The server is driven by the session protocol ([docs/protocol](docs/protocol/README.md)).
It listens for TCP on `server.bindAddress`:`server.controlPort` and for RTP on one UDP
port, `server.rtpPort`, telling clients apart by SSRC. A client opens a session with
REGISTER, giving its `ssrc` and `link`; the server then mixes the audio it gets with that
SSRC and sends the client its mix, with a random server SSRC, to where the client's RTP
comes from (symmetric RTP, followed live when a NAT changes the port). Until the client's
first RTP packet, audio or an empty keepalive, it gets nothing. A REGISTER with `rtpPort`
(client.hcl `fixedRtpPort = true`) fixes the mix to the TCP peer IP and that port instead.
RTP with a client's SSRC from any IP other than its TCP connection's is dropped and
counted (`rejected-source` in the stats line, next to `to <ip:port>`, where the mix goes,
or `none`). The REGISTER response carries the client's effective config. The
session ends with BYE, with a new REGISTER of the same client id (the old SSRC is
dropped), or after `server.sessionTimeoutS` without PING; a TCP close alone keeps it.
Who hears whom comes from the `server.hcl` groups and the mute, deaf and volume in
`state.hcl`, read at start. A client id that is not in `server.hcl` still registers, is
logged and recorded in `state.hcl`, but is neither mixed nor sent anything.

`interkom-client-cli` speaks the session protocol: it registers, applies the config the
server sends, and runs the audio path (mic to the server, the server's mix to the speaker)
from the local IP of its TCP connection. `client.rtpPort` is the local UDP port (0 picks a
free one; `fixedRtpPort = true` also tells the server to send there). The mic is muted (only
keepalives are sent) when the client is muted in every group it is in, or is in no group;
an active SEND-TO (pending or accepted, not refused) overrides that mute. It reads commands from stdin, one per line:
`mute|unmute|deaf|undeaf [groupId]` (all groups without an id), `talk client <id> [exclusive]`,
`talk group <id> [exclusive]`, `stop`, `alarm <clientId> <seconds>`, `volume <0..200>`,
`gain <0..200>` (applied and saved to client.hcl), `status`, `help` and `quit`. Events print as one line
each: `[conn]`, `[conf]`, `[state]`, `[alarm]`, `[media]`, `[error]`. ctrl-c or `quit` sends BYE.
If the audio device cannot be opened the control side keeps running and prints an `[error]`.

Two clients on loopback: `a.hcl` and `b.hcl` hold the ids of Anna and Ben from
`config/server.hcl` (the `client` blocks) and the server address, e.g.
`client { id = "<idA>"  serverHost = "127.0.0.1"  serverPort = 7000 }`. On macOS the AirPlay
receiver holds port 7000: set `controlPort` to e.g. 7100 (in both) or turn AirPlay Receiver off.

```sh
./build/debug/server/interkom-server --config config/server.hcl
./build/debug/client/interkom-client-cli --config a.hcl   # terminal 2
./build/debug/client/interkom-client-cli --config b.hcl   # terminal 3
```

Both print `[conn] connected`, `[conf]` and `[media]`; A and B hear each other. In A's
terminal: `status`, then `mute stage` (B no longer hears A; `[state] stage mute on ...`),
`unmute stage`, `deaf stage` (A hears nothing), `talk group stage`, `stop`,
`alarm <idB> 3` (B plays the alarm tone and prints `[alarm] from <idA> 3s`).
Stop the server with ctrl-c (SIGINT or SIGTERM).

Mute over the protocol: in A's `nc` send `RAPTOR:1:5|MUTE-2-5-1~group:<gid>` with a
group A is in. The answer carries A's mute state in all its groups, e.g.
`RAPTOR:1:5|0~MUTE-2-5-3~groups:<gid>,...~groups.<gid>.mute:1~...`, and `state.hcl`
gets `mute = true`; B's CLI stops hearing A if that was their only common group.
`RAPTOR:1:6|UNMUTE-2-6-0` unmutes A in all its groups. A frame id lower than the last
applied one for that group is answered with the state but not applied. DEAF and
UNDEAF work the same way for listening; `SEND-TO-4-1-2~client:<idB>~exclusive:1` makes
only B hear A until `SEND-STOP-4-2-0`, and `ALARM-4-3-2~client:<idB>~duration:5`
shows up as an ALARM request in B's `nc`.

Reload: with the server and a registered `nc` running, edit `config/server.hcl` (e.g. a group
name). Within about 2 s `nc` shows a `CONF-CHG-3-1-<n>~known:1~...` request with the new value
(answer it with `RAPTOR:1:<n>|0~CONF-CHG-3-1-0`). Break a value: the server logs
`config: <file>:<line>: ...` and sends nothing. `RAPTOR:1:<n>|RELOAD-3-2-0` reloads on demand: 0, or
`460` with `error:` when the file is invalid; the old config stays. A client added to the file
gets its audio at once, a removed one becomes unknown. `server` block fields (except
`pingIntervalMs`) and `audio.*` need a restart: a change is logged as `requires restart` and ignored.
The file watch compares size, mtime and a content hash, once per second. The RTP receiver has
`2 * Mixer::kMaxInputs` (256) stream slots regardless of the client count, so a reload can add clients.

The server prints one line per registered client per `statsIntervalS`: the jitter buffer stats
(see [Stats line](#stats-line)), then `sent` (mix packets sent), `unknown-ssrc`
(packets from no registered SSRC) and `dropped-sends` (sends the full socket buffer
refused). The client prints its jitter buffer stats. ctrl-c stops them. Settings are
runtime structs; see [Configuration](#configuration) and [HCL config](#hcl-config).

## Tray client

`interkom-client-tray` is the beltpack in the system tray (Qt6 Widgets). It is built
next to `interkom-client-cli` when Qt6 is found (`brew install qtbase` on macOS);
`-DINTERKOM_BUILD_TRAY=OFF` skips it, `=ON` fails when Qt6 is missing. On macOS it is an app bundle without a dock icon
(`LSUIElement`), on Windows a GUI-subsystem program.

```sh
interkom-client-tray                    # client.hcl in the platform config directory
interkom-client-tray --config <file>    # this client.hcl
open build/debug/client/interkom-client-tray.app --args --config <file>   # macOS
```

Without `--config` it uses `client.hcl` in Qt's `AppConfigLocation`
(macOS `~/Library/Preferences/interkom/`, Linux `~/.config/interkom/`, Windows
`%LOCALAPPDATA%/interkom/`), written with defaults if missing. As with the CLI, the
client id is generated into the file on first start, and Volume/Gain are saved there.

The icon shows the state: grey with a slash = not connected, green = connected,
orange with a slash = every group muted, red = talking. The context menu:

| Entry | Does |
|---|---|
| status line | client name and connection or talk state (not clickable) |
| one submenu per group: Mute, Deaf | toggles that group |
| Mute all, Deaf all | toggles every group; checked when all groups are |
| Talk to: groups, clients, Exclusive talk | SEND-TO the picked target (exclusive when the toggle is on); picking the active target stops |
| Stop talking | SEND-STOP |
| Alarm: clients | sends that client a 5 s ALARM |
| Volume..., Gain... | 0..200% slider for the local speaker and mic level |
| Quit | stops the session and leaves |

Server commands are disabled while not connected. An incoming ALARM and errors show as
desktop notifications; the same error is shown at most every 30 s. The menu is built from
the session state by `buildTrayMenuModel` (`lib/src/client/TrayMenuModel.hpp`, tested
without Qt); both front-ends sit on `ClientApp` (`lib/src/client/ClientApp.hpp`), which
runs the session and media and reports a state snapshot.

## PipeWire (Linux)

The defaults (device period 128/48000, stream 32 samples at 12 kHz) fit
PipeWire's own defaults (128/48000 is the pulse layer minimum and a power of
two), so no PipeWire config is needed. The client warns if a period is not
one chunk.

## Real-time priority (Linux)

The RTP sender and the server mixing threads ask for `SCHED_FIFO`. Without an
`rtprio` limit Linux refuses, they run at normal priority, and scheduling
delays add jitter (packets in bursts, deeper jitter buffer). The app prints a
yellow warning when that happens.

Fix:

```sh
echo "$USER - rtprio 95" | sudo tee /etc/security/limits.d/99-interkom.conf
```

Then log in again (new session). Check: `ulimit -r` prints 95.

Safety: interkom uses priorities near the minimum, below PipeWire's own
real-time threads.

Undo: remove the file and log in again.

macOS: nothing to do (uses a QoS class).

## Windows

Status: untested. The WASAPI backend (`client/src/audio/wasapi.cpp`) is
written but has never been compiled or run on Windows. The core library
still uses POSIX headers (`unistd.h`, `sys/socket.h`), so the full build
does not work on Windows yet.

Build with Visual Studio 2022 (MSVC) and CMake 3.25+:

```bat
cmake --preset windows
cmake --build --preset windows-debug
```

Backend:

- Default device (`eConsole`), shared mode,
  event-driven (`AUDCLNT_STREAMFLAGS_EVENTCALLBACK`).
- The stream is opened at the stream rate (12 kHz) mono, int16 for the mic
  and float for the speaker; `AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` lets the
  Windows audio engine convert rate and channels to the device mix format
  (like AUHAL on macOS). If mono is refused, stereo is opened and
  down/upmixed (`lib/src/audio/AudioFormat.hpp`).
- Buffer: `playoutChunks` (speaker) or `captureChunks` (mic) device periods.
  Shared mode has an engine period of about 10 ms, so latency is higher than
  on macOS or PipeWire.
- Each stream runs on its own thread with COM (MTA) and MMCSS "Pro Audio".
- If the device is unplugged or reconfigured (`AUDCLNT_E_DEVICE_INVALIDATED`)
  the stream prints an error and stops; it is not reopened.

## Layout

| Path | What |
|---|---|
| `server/src/`, `client/src/` | `interkom-server`, `interkom-client-cli` entry points |
| `lib/src/jitter/` | `JitterBuffer` (heap store, grow/shrink, drift regulator), `Playout` (repeat/skip) |
| `lib/src/Mixer.*`, `lib/src/Subtractor.*`, `lib/src/Input.*` | the `Input` pull graph: mixer, mix-minus |
| `lib/src/rtp/` | uvgRTP sender/receiver; `RtpDemuxReceiver` (server: one port, SSRC demux) |
| `lib/src/mix/` | `Routing`: who hears whom |
| `lib/src/audio/`, `client/src/audio/` | `AudioConfig`/`DeviceConfig` (lib); CoreAudio and PulseAudio backends (client) |
| `lib/src/Config.*` | `ClientConfig`, `ServerConfig`, `validate()` |
| `lib/src/config/` | HCL config models: `ServerConfigFile`, `ClientConfigFile`, `resolveClientConfig()`, `resolveClientDsp()` |
| `lib/src/dsp/` | int32 fixed-point DSP: `Biquad`, `Eq`, `Compressor`, `Limiter`, `DspChain`, `DspNode<Stage>` |
| `lib/src/Converters.hpp` | saturating int64 -> int32 -> int16 conversions, `narrowed<>` |
| `docs/protocol/` | [RAPTOR control protocol](docs/protocol/README.md): framing, commands, sequences (not implemented yet) |
| `docs/mix-tree/` | plan for a mixer/subtractor tree and for audio quality (Polish, not implemented) |

Audio is mono L16 on the wire and at the devices, int32 inside (`Converters.hpp`
saturates, never wraps). One RTP packet is one chunk of `framesPerChunk`
samples (32 at 12 kHz = 2.67 ms); one `pull()` yields exactly one chunk.

## Jitter buffer

`JitterBuffer` turns packets that arrive whenever the network delivers them
into exactly one chunk per `pull()`, on time, forever. `add()` runs on the RTP
receive thread and only copies into a lock-free SPSC inbox; `pull()` runs on
the consumer (the speaker callback, or the server's mixing thread), never waits
and never allocates. One stream (one SSRC) per buffer. Terms: **D** is the
queued depth in samples, **T** the target depth in chunks, **f** =
`framesPerChunk`, a **pull** is one chunk of wall time, a **slot** is the
timeline interval of one chunk.

### Timeline and playout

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

### Policy: levels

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

### Drift regulator

`est` is an exponential average of D (time constant `depthSmoothingPulls`).
With `err = est - T * f`, while `|err| > adjustDeadbandSamples` the pull
consumes `f + 1` (skip, `err > 0`) or `f - 1` (repeat, `err < 0`), at most once
per `adjustEveryPulls` pulls, and `est` moves by one sample for each. Nothing
happens while D is 0. The same mechanism brings D down after a shrink and
absorbs sender clock drift: at the defaults it corrects up to 1 / (2 * f) =
12 500 ppm. `est` is set to D after silence insertion and at start.

### Restart and anchoring

- A packet further than `resyncChunks` from the stream (the cursor once
  running, the newest packet while anchoring) means the sender restarted or
  jumped: the old stream is given up (store and policy reset, level back to
  `startLevel`). `resyncChunks` slots missing in a row mean the sender stopped:
  also a restart (idle).
- A marked first packet that arrives behind its successor is rare; the gap then counts as loss.
- Anchoring: whatever piled up before the first pull is not jitter. The cursor
  starts at `newest - T * f` and anything older is flushed, so a slow start
  costs no latency.

## Configuration

All fields have defaults (pinned by `defaultsKeepToday` in
`lib/tests/config_test.cpp`). Chunks are `framesPerChunk` samples (2.67 ms at the
defaults), "pulls" are chunks of wall time (2.67 ms). Limits are enforced by
`validate()`; the first problem is returned as a string.

### AudioConfig (`lib/src/audio/AudioConfig.hpp`)

| Field | Default | Unit | Meaning |
|---|---|---|---|
| `sampleRate` | 12000 | Hz | both ends must agree; 1..192000 |
| `framesPerChunk` | 32 | samples | one RTP packet / one pull; 1..`kMaxFrames` (960); must match the sender's |

### DeviceConfig (client only)

| Field | Default | Unit | Meaning |
|---|---|---|---|
| `sampleRate` | 48000 | Hz | device rate the period is given at; 1..192000 |
| `framesPerChunk` | 128 | device frames | period requested from the device (PipeWire `node.latency`, CoreAudio buffer size); 1..16384, <= `maxFramesPerSlice`; must last exactly one chunk (checked in `ClientConfig`: `device.framesPerChunk * sampleRate == framesPerChunk * device.sampleRate`) |
| `playoutChunks` | 2 | chunks | PulseAudio speaker `tlength`; 1..64 |
| `minreqChunks` | 1 | chunks | PulseAudio speaker `minreq`; 1..64, <= `playoutChunks` |
| `captureChunks` | 1 | chunks | PulseAudio mic `fragsize`; 1..64 |
| `maxFramesPerSlice` | 4096 | device frames | CoreAudio; 1..16384, >= `framesPerChunk` (checked in `ClientConfig`) |

### ClientConfig / ServerConfig

`ClientConfig` = `audio`, `device`, `jitter` + the fields below; `ServerConfig`
the same without `device`. One `JitterConfig` per server client.

| Field | Default | Unit | Meaning |
|---|---|---|---|
| `bindAddress` | `0.0.0.0` | address | local address RTP receives on; not empty |
| `statsInterval` | 1 | s | period of the stats print; > 0 |
| `rtPriorityOffset` | 10 | priority | added to the base real-time priority of the RTP and mixing threads; 0..98 |

### JitterConfig (`lib/src/jitter/JitterBuffer.hpp`)

Depths are in chunks, the deadband in samples, "pulls" are chunks of wall time.
These fields can be set from an [HCL config file](#hcl-config).

| Field | Default | Unit | Meaning / limit |
|---|---|---|---|
| `depthLevelsChunks` | {2, 4, 10, 40} | chunks | allowed T (5.3, 10.7, 27, 107 ms); strictly increasing, 1..16 levels, each >= 1, top <= `storeChunks` |
| `startLevel` | 1 | index | level at start and after every restart (T = 4, 10.7 ms); < number of levels |
| `inboxChunks` | 256 | chunks | `add()` to `pull()` handoff (683 ms); 1..4096 |
| `storeChunks` | 256 | chunks | packets waiting for their slot (683 ms); 1..4096 |
| `resyncChunks` | 200 | chunks | further off = new stream; that many slots missing in a row = stopped (533 ms); > top level |
| `growLateEvents` | 3 | events | more late events than this in one window raise the level; a run of consecutive late slots is one event; 1..64 |
| `growLateRunChunks` | 20 | slots | a run of consecutive late slots counts as one more event per this many slots; 1..65535 |
| `growWindowMs` | 1000 | ms | the window of the late events; 1..60000 |
| `shrinkHoldMs` | 5000 | ms | how long D must keep its spare before the level drops; 1..600000 |
| `shrinkMarginChunks` | 1 | chunks | spare chunks that must remain above the observed worst dip of D after shrinking, for levels of 10 chunks and more (smaller levels need none); <= top level |
| `shrinkAllowedLost` | 2 | slots | a shrink is refused when more slots were lost in the window; 0..65535; **a value to tune from measurements** |
| `depthSmoothingPulls` | 400 | pulls | time constant of the depth average (1 s); 1..65535 |
| `adjustDeadbandSamples` | 16 | samples | no correction while `est` is this close to T; < `framesPerChunk` (cross-check) |
| `adjustEveryPulls` | 2 | pulls | at most one skip or repeat per this many pulls; 1..65535 |
| `marginFromChunks` | 10 | chunks | levels from this T on keep `shrinkMarginChunks`; >= 1 |
| `maxHoleChunks` | 8 | chunks | the queue is followed across holes of at most this many missing slots; <= `storeChunks` |

Cross-checks run only by `validate(ClientConfig)` and `validate(ServerConfig)`:

- `resyncFits`: `resyncChunks * framesPerChunk` fits int32.
- `bandsFit`: `adjustDeadbandSamples < framesPerChunk`, so a one-chunk change
  of T is always acted on.

Plus, for the client, `maxFramesPerSlice >= framesPerChunk`, and the device
period must last exactly one chunk: `device.framesPerChunk * audio.sampleRate
== audio.framesPerChunk * device.sampleRate` (128/48000 == 32/12000).

## HCL config

Both programs read [HCL](https://github.com/hashicorp/hcl) files. Every field
with a short comment: `config/server.hcl`, `config/client.hcl`. Fields left out keep
their defaults; an unknown attribute or block, a wrong type or a bad value is an
error `config: <file>:<line>: <message>` and the program exits.

- `interkom-server --config server.hcl ...`: the `server`, `audio`, `dsp` (see [DSP](#dsp)),
  `jitter "<link>"` (`ethernet`, `wifi`; any `JitterConfig` field), `client "<uuid>"` and `group "<gid>"`
  blocks. Client ids are lowercased on load. A client may force its link and override single jitter
  fields and single `dsp { input { ... } }` fields. Until the
  session protocol exists every command-line client uses the `ethernet` profile.
- `interkom-client-cli --config client.hcl ...`: the `client` block (id, link, server,
  ports, volume, gain) and the `device` block (`DeviceConfig`). A missing `id` is
  generated (random UUID v4) and written back, comments are kept. Until the
  protocol delivers the audio settings (phase 12) the client CLI uses the default audio settings.
- `--check-config <file>` (either program) validates the file, prints a summary and
  exits 0, or prints the error and exits 1.

## DSP

`lib/src/dsp/`, configured by the `dsp` block of `server.hcl` (not yet in the audio graph).
`dsp.input` runs on each client's microphone: highpass → lowpass → eq (4 bands) →
compressor → limiter; `dsp.output` is a limiter on every output mix. Disabled stages are
skipped (bit-exact). Missing blocks are disabled, except the output limiter (-1 dB).
A `client` block may hold `dsp { input { ... } }` with single fields that replace the
global ones (`resolveClientDsp()`). For `eq` bands: a client `band "N"` that sets only fields
keeps the global `enabled` of that band; `enabled = false` disables it, `enabled = true`
enables it; a band the global block does not define is added enabled. In the global block a
`band` without `enabled` is enabled. Levels are dBFS against int16 full scale (32767).
Validated for every stage, enabled or not (the frequency upper bound only when enabled): frequency 10 Hz .. below `sampleRate / 2`, q in (0, 20],
gain -15..15 dB, threshold -60..0, ratio 1..20, attack 0.1..1000 ms, release 1..5000 ms,
makeup and knee 0..24 dB, ceiling -40..0.

- **Biquad**: RBJ Audio EQ Cookbook (highpass, lowpass, peaking, lowShelf, highShelf;
  highpass/lowpass in the chain are Butterworth, q = 1/sqrt(2)). Coefficients designed in
  double on the control thread, applied as Q4.27 int32 in direct form I with an int64
  accumulator; the rounding remainder is fed into the next sample (first-order error
  feedback), so a highpass removes DC exactly. Samples and history saturate at ±2^27.
- **Compressor**: feed-forward, peak envelope with one-pole attack/release (Q2.30
  coefficients `1 - exp(-1/(t·fs))`), envelope in Q.8 samples. Gain from a table built on the
  control thread (32 steps per octave of envelope, linear interpolation, Q8.24), soft knee as
  in Giannoulis et al.: no libm per sample.
- **Limiter**: instant attack, one-pole release, no lookahead; gain `ceiling / |x|` per sample
  (integer division), output also clipped to the ceiling, so it never exceeds it.
- **Threads**: same scheme as the `Mixer` layouts. `setConfig()` on the control thread
  publishes a whole parameter set into a 3-slot pool (`ParameterPool`: an atomic pointer to the
  latest slot plus the version RT last took); `produce()` takes the latest with one atomic load.
  A slot is rewritten only once RT has taken a newer version, so control can publish twice
  between two ticks and a third publish returns false (retry after a tick). Filter state
  survives updates. `produce()` never allocates (checked in `dsp_test`).

## State DB

The server keeps live state in a separate HCL file, `server.dbPath` (example:
`config/state.hcl`). It holds per client and group `mute`, `deaf` and `volume`
(percent 0..200; defaults false, false, 100) and `unknown "<uuid>"` entries for
clients not in `server.hcl` (`firstSeen`, `lastSeen`, `link`, `type`, UTC).
A missing file is an empty database, created on the first change. Every change is
saved at once and only the changed attributes are rewritten, so comments stay.
At startup the server removes entries of clients and groups no longer in the config
and unknown entries that are configured now. `--check-config` on the server also
checks this file and prints a summary; errors read `config: <file>:<line>: <message>`.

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

## Mixer

`Mixer` (`lib/src/Mixer.hpp`) is an `Input` that sums its inputs into one chunk,
each times its weight over `kUnityWeight` (128 = gain 1.0): `sum(weight * x)`
accumulated in int64, shifted right by 7 with rounding to nearest, then
saturated (never wrapped) to int32; clipping to int16 happens on the way out.
Headroom: 128 full-scale inputs at weight 255 peak near 2^23, far inside int32.
Mixers nest. Mix-minus is one `Mixer` of everyone plus a `Subtractor` per
listener that takes the listener's own input back out of the sum, exactly. The
server publishes every client's jitter buffer with weight `kUnityWeight`.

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
[docs/mix-tree/README.md](docs/mix-tree/README.md) (Polish); the audio-quality
plan is its section 11.

## Server RTP port

`RtpDemuxReceiver` (`lib/src/rtp/RtpDemuxReceiver.hpp`) is the server's one UDP
port for all clients. A receive thread reads each datagram, decodes L16 and
calls the callback registered for its SSRC; unknown SSRCs and malformed
packets are dropped and counted. `sendTo()` sends from the same socket, so
clients (and their NATs) see one server address and port.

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
- **Socket.** `RtpDemuxConfig` sets the receive buffer (default 4 MiB, a warning if the OS grants less) and the
  receive thread's real-time priority offset. An IPv6 bind is dual-stack: IPv4 clients work, and `sendTo()`
  maps IPv4 endpoints to `::ffff:a.b.c.d`. Datagrams over 2048 bytes are dropped as malformed. `sendTo()` may be
  called from one thread at a time, but not while `stop()` runs. The socket is non-blocking: a send into a
  full buffer is dropped and counted (`getSendDroppedCount()`), so `tick()` never waits.
- **Stop.** The receive loop polls for 20 ms at a time, so it notices `stop()`.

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

## Control server

`ControlServer` (`lib/src/control/ControlServer.hpp`) is the TCP side of RAPTOR on
one io_context thread. Limits live in `ControlServerConfig`:

- **Connections.** Over `maxConnections` a new connection is accepted and closed at once.
  A failed accept (e.g. out of file descriptors) pauses `acceptRetryDelay` and is logged once per burst.
- **Deadlines.** First bytes within `sniffDeadline`; a raw connection without a session
  (never registered, or after BYE or expiry) is closed after `registerDeadline`. Checked on each tick.
- **Write queue.** A connection with more than `maxQueuedWriteBytes` queued (a client that does not read) is dropped.
- **WebSocket.** A `GET ` connection must send its whole header (max 8 KiB) within `sniffDeadline`;
  after the upgrade it follows the raw rules (session within `registerDeadline`, write cap).
- **Stop.** After `stop()` pending timer and accept handlers do nothing.
- **Frame ids.** `SessionRegistry` keeps a client's highest frame ids only while its session lives
  (kept across a re-register, dropped on BYE and expiry).

### Web clients

Browsers connect to `ws://host:controlPort/raptor` (same port as raw TCP) and send one
protocol frame per text message, without the trailing LF.
Fragmented messages are not supported by design (the server closes with 1003); send each frame as one message. Sessions behave exactly as on raw TCP.
`tools/ws-test.html` is a small page to try it: open it, connect, send a line, read the replies.
Origin is only logged: browsers on any site can reach the WS endpoint (Origin allowlist is a TODO).
The WebSocket code is `lib/src/control/WebSocket.{hpp,cpp}`; the rules are in `docs/protocol/README.md`.

`ServerCommands` (`lib/src/server/ServerCommands.hpp`) answers MUTE/UNMUTE/DEAF/UNDEAF,
SEND-TO/SEND-STOP and ALARM and sends the server's own requests:

- **Client mute/deaf.** Checked in the spec order: session and known client, named group
  (404 for the whole command), then per group the stored highest client frame id. Every
  answer after the session check carries the state of that kind for all the client's groups;
  a failed DB save is 500. An applied command drops the server's overlapping pending slot.
- **Server mute/deaf.** `requestClientState` writes the DB at once, then sends the request
  every second, with the slot rules of the spec, until answered or the session ends. No UI yet.
- **SEND-TO.** One per client, in memory in `ServerCore`, dropped with the session.
- **ALARM.** Forwarded to the target's connection; the sender gets 0 without waiting.
- **SET-VOLUME/SET-GAIN.** `requestClientVolume`/`requestClientGain` send once (not retried).
