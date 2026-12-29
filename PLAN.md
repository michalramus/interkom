# Plan: interkom v2

## Decisions

- **Layout**: one root CMake, subdirectories:
  - `lib/`: shared library (rtp, jitter, Mixer/Subtractor, Input, Converters, Clock, ThreadPriority, DSP, HCL, protocol codec, asio networking).
  - `server/`: `interkom-server`.
  - `client/`: client core (audio backends coreaudio/pulse/wasapi) + `interkom-client-cli` + `interkom-client-tray` (Qt6).
  - Platforms: macOS, Linux, Windows.
- **Kept**: rtp, audio paths, jitter, Mixer, Subtractor. **Rewritten**: Config, ConfigFile, cli, both mains. New mix graph manager configures the existing Mixers.
- **HCL**: tree-sitter-hcl (FetchContent) + own layer: typed reads, edits keeping comments (replace value, add/remove block), atomic write (tmp + rename).
- **Networking**: standalone asio. Client core runs on its own thread; Qt gets events via signals.
- **Protocol** (`docs/protocol/`, English):
  - TCP, one port. WebSocket later on the same port, sniffed by the first bytes (`GET ` vs `RAPTOR:`).
  - Frame: `RAPTOR:<ver>:<frame-id>|<NAME>-<class>-<id>-<argc>~arg:val~arg2:val2\n`.
  - Response: `RAPTOR:<ver>:<frame-id>|<code>~<NAME>-<class>-<id>-<argc>~...\n`, echoes the request frame id; codes modeled on HTTP, 0 = ok.
  - `| ~ : \n` escaped inside values.
- **RTP**: one server UDP port, clients told apart by SSRC (one UDP socket, SSRC demux in our own code). Client picks a random SSRC at registration. The SSRC is never stored in the DB: an in-memory session object maps client id ↔ current SSRC; packets with an unknown SSRC are dropped. Muted client sends no RTP audio. Server sends no RTP to a deaf client or one with nothing to hear; the client's jitter buffer treats that as silence, not loss.
  - Symmetric RTP by default: the server sends a client's mix to the source address and port of its latest RTP packet (audio or keepalive), updated live. Packets with the client's SSRC are accepted only from the IP of its TCP control connection; others are dropped and counted. Until the first packet the server sends that client nothing.
  - Keepalive: RTP header only (no payload, same SSRC and PT, marker 0), right after REGISTER and every 5 s while no audio is sent (also while muted).
  - client.hcl `fixedRtpPort = false` (default). When true, REGISTER carries `rtpPort` and the server sends to TCP peer IP + `rtpPort` without learning.
- **Session**:
  - Client pings every 1 s, forever. "No session" reply or broken TCP → reconnect + re-register.
  - Server resets a client's RTP on re-registration or after 5 min without ping.
  - MUTE/UNMUTE, DEAF/UNDEAF both ways; sender retries every 1 s until confirmed.
  - Conflicting C→S mute/deaf commands: highest client frame-id wins (client ids monotonic per process, REGISTER `instance` detects restarts, server keeps ids in memory); S→C changes always apply.
- **Server is master of config**:
  - Config HCL: globals (audio, jitter profiles for ethernet and wifi, DSP), clients with overrides (e.g. force wifi), groups with members.
  - DB HCL (edited live by the server): per client per group mute, deaf, volume; unknown clients.
  - Reload on file change or RELOAD command. Invalid config → keep old, log error. Then CONF-CHG to every client; clients removed from config are cleaned from the DB.
- **Unknown client**: registers, belongs to no group; logged and written to the DB. Protocol event comes later with the admin panel.
- **Client config HCL**: id (UUID generated on first start), link type (ethernet/wifi), volume, mic gain, server host and port. Volume/gain changed from the tray or by the server (SET-VOLUME, SET-GAIN) are applied and saved.
- **ALARM**: info the server forwards to one client (`client`, `duration`, no group alarm); the receiver signals on its own hardware (desktop: generated varying tone, dedicated device: buzzer).
- **Mix**: each listener hears the sum of non-muted members of its groups (weight from DB), minus itself, each source once, unless deaf in that group. Plus active SEND-TO (`client` or `group`, `exclusive`: 1 = only the target hears, 0 = target + own groups), ended by SEND-STOP; a direct SEND-TO is heard even by a deaf client, a group SEND-TO not by members deaf in that group. Naive per-listener Mixer for now (`docs/mix-tree` optimisation later).
- **DSP** (int32): per client input: filters, EQ, compressor, limiter. Limiter on every output mix. Parameters from server config, global with per-client override.

## Phases

| # | Phase | Complexity | Status |
|---|---|---|---|
| 1 | Split into `lib/`, `server/`, `client/`; rename binaries; behaviour unchanged, all tests green | normal | done |
| 2 | Protocol docs `docs/protocol/`: framing, escaping, name grammar, class/id/response-code tables, all commands, sequence diagrams; user approves before code | normal | done |
| 3 | Protocol codec: encode/decode, escaping, name parse, response codes, line splitter with length limit | normal | done |
| 4 | HCL: tree-sitter FetchContent, `HclDocument` read/edit/atomic write, comments kept, errors with line | complex | done |
| 5 | Config models: server (globals, clients + overrides, groups, link profiles), client (UUID, saved volume/gain); `validate()`; effective client config | normal | done |
| 6 | State DB: mute/deaf/volume per client per group, unknown clients, cleanup, round-trip | normal | done |
| 7 | DSP: biquad (HP/LP/peak/shelf), EQ, compressor, limiter as int32 `Input` nodes built from config; DSP config models and server.hcl blocks added here | complex | done |
| 8 | Mix manager: uvgRTP multi-SSRC spike first; DSP per input, Mixer per listener, output limiter, rebuild on change, no RTP to deaf/silent clients; who-hears-whom matrix tests | complex | done |
| 9 | Server A: asio TCP, REGISTER (→ CONF + mute list), PING, BYE, resets, unknown client | complex | done |
| 10 | Server B: MUTE/UNMUTE, DEAF/UNDEAF with retry + DB, SEND-TO/SEND-STOP, ALARM, SET-VOLUME, SET-GAIN | normal | done |
| 10b | Symmetric RTP: server sends the mix to the learned source address, RTP keepalive, `fixedRtpPort` | normal | done |
| 11 | Server C: reload (file watch + RELOAD), validate, CONF-CHG, DB cleanup | normal | done |
| 12 | Client core + CLI: register, ping forever, reconnect, apply CONF, mute stops RTP, retry, alarm tone, volume/gain saved | complex | done |
| 13 | WASAPI audio backend | complex | done |
| 14 | Qt6 tray client: mute/deaf per group, SEND-TO, ALARM, volume/gain, status | normal | done |
| 15 | WebSocket on the TCP port | normal | done |
| 16 | README and docs | normal | done |
| 17 | Audio device failure wired into app/tray (poll `hasFailed`, retry media every 2 s) | normal | done |
| 18 | Config by names: `client "<name>" { id, link, display = [...] }`, `group "<name>" { members = [names] }`, state.hcl by names; default controlPort 7700 | normal | done (in 21) |
| 19 | Remove uvgRTP; simplest possible RTP code (one socket, header, packetizer; no extra objects) | normal | done |
| 20 | Protocol v2 spec: control over UDP (own port; WS for web stays on TCP same port number), Bolero model (JOIN/LEAVE, SET-LISTEN-VOLUME, TALK/TALK-STOP, TALKERS, dim on direct talk), names as targets, `display` in CONF; drop MUTE/DEAF/SEND-TO/exclusive | complex | done |
| 21 | Server on protocol v2: UDP control transport, duplicate-request cache, sessions bound to client address, Bolero routing + dim | complex | done |
| 22 | Client on protocol v2: UDP session, ClientApp, CLI (join/leave/talk/stop/reply), tray menu from `display` | complex | |
| 22b | Tray: Caps Lock as talk key for the active key (tap = latch talk on/off, hold = push-to-talk); active key chosen in the tray menu; global hook: macOS CGEventTap (Accessibility permission), Windows low-level keyboard hook (untested), Linux later; Caps Lock's own function suppressed while enabled; toggle in menu | complex | |
| 23 | Docs after v2 | normal | |

## Known open items

- **Windows port** (postponed): the core library uses POSIX headers (`unistd.h`, `sys/socket.h`); the WASAPI backend has never been compiled or run ([docs/windows.md](docs/windows.md)).
- **Origin allowlist for WebSocket**: not wanted for now; the `Origin` header is only logged.
- **Admin protocol**: config editing over the protocol, and an event for an unknown client registering.
- **Mix-tree optimisation**: fewer mixer/subtractor operations per sample, see [docs/mix-tree](docs/mix-tree/README.md).
- **Permissions** (later, admin panel): who may listen/talk where; for now every group member may JOIN and TALK.

## v2 model (phases 18–23)

- **Config (server.hcl)**: `group "<name>" {}` declares groups. `client "<name>" { id = "<uuid>"; link; key "<group or client name>" { autoJoin; autoTalk } ... }` — keys are what the client's tray/display shows, in order; membership follows from keys. Names are unique within the config; the id only binds a beltpack to a client.
- **State (state.hcl)**: per client per key `hear`, `talk`, `volume`, and `adhoc = true` for targets joined outside the configured keys. `autoJoin`/`autoTalk` are the start state when no entry exists. Talk and hear survive reconnects and server restarts.
- **Protocol v2** (control over UDP on its own port, default 7700; WebSocket for browsers stays on TCP with the same port number; datagrams up to 8 KiB, IP fragmentation allowed): JOIN/LEAVE `target` (hear on/off), TALK/TALK-STOP `target` (talk on/off), SET-LISTEN-VOLUME `target volume`, ADD-KEY/REMOVE-KEY (server edits server.hcl, reloads, CONF-CHG), TALKERS (S→C: who talks to me, via group or direct). Targets are names. MUTE/UNMUTE, DEAF/UNDEAF, SEND-TO/SEND-STOP and `exclusive` are removed. Highest-client-frame-id rule stays. Session lives without TCP; the server learns the client address from its datagrams (same IP rule for RTP).
- **Mix**: a listener hears, once each at the highest volume, every client talking to a group it hears or talking directly to it; never itself. A direct talk to a listener dims the rest of its mix by `dimDb` (default -12 dB). A client sends mic audio only while it talks to something; otherwise keepalives.
- **No permissions**: live environment, anyone may join and talk anywhere; the admin panel edits config later.
