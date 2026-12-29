# Configuration

Back to the [README](../README.md). All fields have defaults (pinned by `defaultsKeepToday` in `lib/tests/config_test.cpp`).

## HCL files

Both programs read [HCL](https://github.com/hashicorp/hcl) files. Every field has a short comment in
the examples [`config/server.hcl`](../config/server.hcl), [`config/client.hcl`](../config/client.hcl) and
[`config/state.hcl`](../config/state.hcl). Fields left out keep their defaults; an unknown attribute or block,
a wrong type or a bad value is an error `config: <file>:<line>: <message>` and the program exits.

- `interkom-server --config server.hcl`: the `server`, `audio`, `dsp` (see [DSP](dsp.md)),
  `jitter "<link>"` (`ethernet`, `wifi`; any `JitterConfig` field), `client "<uuid>"` and `group "<gid>"`
  blocks. Client ids are lowercased on load. A client may force its link and override single jitter
  fields and single `dsp { input { ... } }` fields. The `server` block holds `domainId`, `bindAddress`,
  `controlPort`, `rtpPort`, `dbPath`, `sessionTimeoutS`, `pingIntervalMs`, `statsIntervalS` and `rtPriorityOffset`.
- `interkom-client-cli --config client.hcl` and `interkom-client-tray`: the `client` block (id, link,
  serverHost, serverPort, rtpPort, fixedRtpPort, volume, gain) and the `device` block (`DeviceConfig`).
  A missing `id` is generated (random UUID v4) and written back, comments are kept. The audio and jitter
  settings come from the server in the REGISTER response.
- `--check-config <file>` (server and CLI) validates the file, prints a summary and
  exits 0, or prints the error and exits 1.

## Reload

The server polls `server.hcl` once per second by size, mtime and content hash and reloads
when the file has changed and stayed the same over two polls. The RELOAD command
([commands.md](protocol/commands.md)) does the same on demand.

- An invalid file logs `config: <file>:<line>: <message>`, the old config stays and RELOAD answers `460`.
- Restart-only settings: the `server` block fields except `pingIntervalMs`, and `audio.*`.
  A changed value is logged as `requires restart, keeping the old value` and ignored.
- A client added to the file gets its audio at once; a removed one becomes unknown.
- `state.hcl` is read at start and cleaned against the config, and cleaned again on every reload.
- Connected clients get the new config in a CONF-CHG request.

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

## Settings reference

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
| `bindAddress` | `0.0.0.0` | address | local IPv4 address RTP receives on; `::` is rejected |
| `statsInterval` | 1 | s | period of the stats print; > 0 |
| `rtPriorityOffset` | 10 | priority | added to the base real-time priority of the RTP and mixing threads; 0..98 |

### JitterConfig (`lib/src/jitter/JitterBuffer.hpp`)

Depths are in chunks, the deadband in samples, "pulls" are chunks of wall time.
These fields can be set from an [HCL config file](#hcl-files).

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
