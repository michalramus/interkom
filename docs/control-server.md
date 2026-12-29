# Control server

Back to the [README](../README.md). Protocol: [docs/protocol](protocol/README.md).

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

## Web clients

Browsers connect to `ws://host:controlPort/raptor` (same port as raw TCP) and send one
protocol frame per text message, without the trailing LF.
Fragmented messages are not supported by design (the server closes with 1003); send each frame as one message. Sessions behave exactly as on raw TCP.
[`tools/ws-test.html`](../tools/ws-test.html) is a small page to try it: open it, connect, send a line, read the replies.
Origin is only logged: browsers on any site can reach the WS endpoint (an Origin allowlist is not implemented yet).
The WebSocket code is `lib/src/control/WebSocket.{hpp,cpp}`; the rules are in [docs/protocol](protocol/README.md).

## Server commands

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
