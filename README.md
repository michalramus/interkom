# interkom

Intercom over RTP: clients (beltpacks) send their microphone to a server, which sends
each of them a mix of everyone they should hear. Audio is mono L16 at 12 kHz in 2.67 ms
packets; control (register, mute, deaf, talk, alarm, config) is a text protocol over TCP.

## Overview

| Part | What |
|---|---|
| `interkom-server` | Terminal program. Listens for control on TCP and audio on one UDP port, mixes per listener, keeps live state in `state.hcl`. Needs no audio device. |
| `interkom-client-cli` | Terminal client: registers, plays the mix, sends the mic, takes commands from stdin. |
| `interkom-client-tray` | The same client as a Qt6 system tray app. |
| RAPTOR protocol | The control protocol, over raw TCP or WebSocket on the same port: [docs/protocol](docs/protocol/README.md). |

## Building

Needs CMake 3.25+ and a C++20 compiler.

```sh
cmake --preset debug          # or: release
cmake --build --preset debug
ctest --test-dir build/debug --output-on-failure
```

Binaries land in `build/debug/server/` and `build/debug/client/`.

- Fetched by CMake at configure time: standalone asio, tree-sitter and tree-sitter-hcl.
  RTP is our own small code on plain UDP sockets, no RTP library.
- `interkom-server` is always built.
- `interkom-client-cli` is built when an audio backend is found: CoreAudio on macOS,
  libpulse on Linux (`libpulse-dev`; PipeWire works through its pulse layer).
- `interkom-client-tray` is built when Qt6 Widgets is found (`brew install qtbase` on macOS).
  `-DINTERKOM_BUILD_TRAY=OFF` skips it, `=ON` fails when Qt6 is missing.
- Windows: not usable yet. The WASAPI backend is written but untested, and the core library
  still uses POSIX headers. See [docs/windows.md](docs/windows.md).

## Configuration

Three HCL files, with commented examples in [`config/`](config/):

| File | Used by | Holds |
|---|---|---|
| [`server.hcl`](config/server.hcl) | server | ports, audio format, DSP, jitter profiles per link type, clients and groups |
| [`client.hcl`](config/client.hcl) | CLI and tray | client id (generated on first start), link type, server address, ports, volume, gain, device buffers |
| [`state.hcl`](config/state.hcl) | server (edited live) | per client and group mute, deaf, volume; unknown clients |

Fields left out keep their defaults; a bad value is reported as `config: <file>:<line>: <message>`.
v1 config/state files are not read by v2.
The server reloads `server.hcl` on change or on the RELOAD command (see
[Reload](docs/configuration.md#reload)). Field reference: [docs/configuration.md](docs/configuration.md).

## Running

```sh
interkom-server --config <server.hcl>
interkom-server --check-config <server.hcl>
interkom-client-cli --config <client.hcl>
interkom-client-cli --check-config <client.hcl>
interkom-client-tray [--config <client.hcl>]
```

`--check-config` validates the file, prints a summary and exits 0, or prints the error and exits 1.
Stop a program with ctrl-c.

### Server

The server prints one stats line per registered client every `statsIntervalS`: the jitter
buffer stats ([fields](docs/jitter-buffer.md#stats-line)), then `sent` (mix packets sent),
`unknown-ssrc` (packets from no registered SSRC), `dropped-sends` (sends the full socket
buffer refused), `rejected-source` (see below) and `to <ip:port>`, where the mix goes, or `none`.
A client id that is not in `server.hcl` still registers and is recorded in `state.hcl`, but is
neither mixed nor sent anything.

### CLI client

`interkom-client-cli` registers, applies the config the server sends and runs the audio path.
Commands are read from stdin, one per line:

| Command | Does |
|---|---|
| `mute\|unmute\|deaf\|undeaf [groupId]` | one group, or all groups without an id |
| `talk client <id> [exclusive]`, `talk group <id> [exclusive]` | SEND-TO; `exclusive`: only the target hears |
| `stop` | SEND-STOP |
| `alarm <clientId> <seconds>` | ring another client |
| `volume <0..200>`, `gain <0..200>` | speaker and mic level in percent, saved to client.hcl |
| `status`, `help`, `quit` | `quit` (or ctrl-c) sends BYE |

Events print as one line each: `[conn]`, `[conf]`, `[state]`, `[alarm]`, `[media]`, `[error]`.
The mic sends only keepalives while the client is muted in every group it is in (or is in none);
an active SEND-TO overrides that. If the audio device cannot be opened the control side keeps
running and prints an `[error]`.

Try it with two clients on one machine: write `a.hcl` and `b.hcl` holding the ids of Anna and
Ben from `config/server.hcl` and the server address, e.g.
`client { id = "<idA>"  serverHost = "127.0.0.1"  serverPort = 7000 }`.

```sh
./build/debug/server/interkom-server --config config/server.hcl
./build/debug/client/interkom-client-cli --config a.hcl   # terminal 2
./build/debug/client/interkom-client-cli --config b.hcl   # terminal 3
```

Both print `[conn] connected`, `[conf]` and `[media]`; A and B hear each other. In A's terminal:
`status`, `mute stage` (B no longer hears A), `unmute stage`, `deaf stage` (A hears nothing),
`talk group stage`, `stop`, `alarm <idB> 3` (B plays the alarm tone).

### Tray client

`interkom-client-tray` is the beltpack in the system tray (Qt6 Widgets). On macOS it is an app bundle without a
dock icon (`LSUIElement`).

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

### Web test page

[`tools/ws-test.html`](tools/ws-test.html) talks RAPTOR over WebSocket: open it in a browser,
connect to `ws://<host>:<controlPort>/raptor`, send a frame, read the replies. Raw TCP works too:
`nc <host> <controlPort>` and type frames (examples in [commands.md](docs/protocol/commands.md)). See
[docs/control-server.md](docs/control-server.md) and [docs/protocol](docs/protocol/README.md).

### Try the protocol with nc

With the server running on `config/server.hcl`, `nc <host> 7000` and type one frame per line
(client ids are the ones in that file; the group is `stage`):

```
RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
RAPTOR:1:2|PING-1-2-1~clientId:7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10
RAPTOR:1:3|MUTE-2-5-1~group:stage
RAPTOR:1:4|UNMUTE-2-6-0
RAPTOR:1:5|SEND-TO-4-1-2~client:c1f4e8d6-2b3a-4a7e-8d90-5f6a7b8c9d01~exclusive:0
RAPTOR:1:6|SEND-STOP-4-2-0
RAPTOR:1:7|ALARM-4-3-2~client:c1f4e8d6-2b3a-4a7e-8d90-5f6a7b8c9d01~duration:5
```

Each gets a `0~...` response; the ALARM needs the second client registered in another `nc`
(else `480`). Details in [commands.md](docs/protocol/commands.md).

## Layout

| Path | What |
|---|---|
| `server/` | `interkom-server` entry point |
| `client/` | `interkom-client-cli` (`src/`), the Qt6 tray app (`tray/`), audio backends (`src/audio/`: CoreAudio, PulseAudio, WASAPI) |
| `lib/src/` | `interkom_core`, shared by both: |
| `lib/src/jitter/` | `JitterBuffer`, `Playout` |
| `lib/src/mix/` | `Routing` (who hears whom), `MixEngine` (per-listener mix) |
| `lib/src/Mixer.*`, `Input.*`, `Subtractor.*` | the `Input` pull graph |
| `lib/src/rtp/` | `UdpSocket` (asio, IPv4), RTP header parse and `RtpPacketizer`, `RtpDemuxReceiver` (server: one port, SSRC demux), `ClientRtpSocket` |
| `lib/src/dsp/` | int32 fixed-point `Biquad`, `Eq`, `Compressor`, `Limiter`, `DspChain` |
| `lib/src/control/`, `lib/src/protocol/` | `ControlServer` (TCP + WebSocket), RAPTOR frame codec |
| `lib/src/server/`, `lib/src/client/` | server core and commands; client session, media, app, tray menu model |
| `lib/src/config/`, `lib/src/hcl/`, `lib/src/state/` | HCL layer, config models, `StateDb` |
| `lib/tests/` | all tests (`ctest`) |
| `config/`, `tools/` | example config files, `ws-test.html` |
| `docs/` | the documents listed below |

Audio is mono L16 on the wire and at the devices, int32 inside (`Converters.hpp`
saturates, never wraps). One RTP packet is one chunk of `framesPerChunk`
samples (32 at 12 kHz = 2.67 ms); one `pull()` yields exactly one chunk.

## How it works

### Session and symmetric RTP

- A client opens a session with REGISTER (`ssrc`, `link`); the response carries its effective
  config. It then PINGs every second; the session ends with BYE, a new REGISTER of the same
  client id, or `sessionTimeoutS` without PING. A dropped TCP connection alone keeps it.
- RTP is IPv4 only. The server listens on one UDP port and tells clients apart by SSRC; a client
  takes any packet from the server's address whatever its SSRC. It sends a client's
  mix, with a random server SSRC, to the source address and port of that client's latest RTP
  packet (symmetric RTP, so NATs work and a changed port is followed). Until the first packet
  the client gets nothing.
- Keepalive: the client sends an RTP header with no payload right after REGISTER and every 5 s
  while it sends no audio (also while muted), so the server learns and keeps the address.
- `fixedRtpPort = true` in client.hcl: REGISTER carries `rtpPort` and the server sends to the TCP
  peer IP and that port without learning.
- RTP with a client's SSRC from an IP other than its TCP connection's is dropped and counted
  (`rejected-source`).

### Mix and routing

Each listener hears the sum of the non-muted members of its groups (weight from the volume in
`state.hcl`), minus itself, each source once, unless it is deaf in that group. An active
SEND-TO adds the sender for the target (a client or a group); with `exclusive` only the target
hears the sender. A listener with nothing to hear gets no RTP. A client nobody hears sends no
audio. Details: [docs/mix-engine.md](docs/mix-engine.md).

### DSP

Each client's microphone runs through highpass, lowpass, 4-band EQ, compressor and limiter;
every output mix ends in a limiter. All are int32 fixed point and set in `server.hcl`, with
per-client overrides: [docs/dsp.md](docs/dsp.md).

### Jitter buffer

One per client on the server and one on each client. It turns packets arriving whenever the
network delivers them into exactly one chunk per pull, using a few depth levels that grow on
late packets and shrink when the spare is never used, and corrects clock drift one sample at
a time: [docs/jitter-buffer.md](docs/jitter-buffer.md).

## Documents

| Document | Content |
|---|---|
| [docs/protocol](docs/protocol/README.md) | RAPTOR protocol: framing, commands, sequences |
| [docs/configuration.md](docs/configuration.md) | HCL files, state DB, field reference |
| [docs/jitter-buffer.md](docs/jitter-buffer.md) | jitter buffer design and stats line |
| [docs/dsp.md](docs/dsp.md) | DSP stages and their parameters |
| [docs/mix-engine.md](docs/mix-engine.md) | Mixer, routing, mix engine, server RTP port |
| [docs/control-server.md](docs/control-server.md) | control server limits, web clients, server commands |
| [docs/windows.md](docs/windows.md) | Windows status and WASAPI backend |
| [docs/mix-tree](docs/mix-tree/README.md) | plan for a mixer tree (Polish, not implemented) |
| [PLAN.md](PLAN.md) | project plan and status |

## Troubleshooting

- **Port 7000 is taken on macOS.** The AirPlay Receiver listens there. Set `controlPort` to
  another port (e.g. 7100) in server.hcl and `serverPort` in client.hcl, or turn AirPlay
  Receiver off (System Settings, General, AirDrop & Handoff).
- **No audio from the server behind NAT or a firewall.** The server sends to where the client's
  RTP comes from, so the client's keepalive must reach UDP `rtpPort` of the server. Open that
  port on the server. If `to none` stays in the stats line, no RTP from the client arrived yet.
  If `rejected-source` grows, the RTP comes from another IP than the TCP connection (a proxy or
  a VPN). `fixedRtpPort = true` with a forwarded port is the fallback.
- **Packets in bursts, deep jitter buffer on Linux.** Real-time priority was refused, see below.
- **Wrong sample rate or chunk size.** Client and server must agree on `audio`; the client takes
  it from the server, but a `device` period must last exactly one chunk (128 frames at 48 kHz
  for 32 at 12 kHz).

### Real-time priority (Linux)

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

### PipeWire (Linux)

The defaults (device period 128/48000, stream 32 samples at 12 kHz) fit
PipeWire's own defaults (128/48000 is the pulse layer minimum and a power of
two), so no PipeWire config is needed. The client warns if a period is not
one chunk.
