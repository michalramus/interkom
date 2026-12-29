# Control server

Back to the [README](../README.md). Protocol: [docs/protocol](protocol/README.md).

`UdpControlServer` (`lib/src/control/UdpControlServer.hpp`) runs protocol v2 on one
io_context thread: one UDP socket on `controlPort`, plus WebSocket on the same TCP port.
It resends server requests, caches responses for duplicates (`ResponseCache`) and hands
requests to a `PeerHandler`. The TCP side is `ControlServer` (`lib/src/control/ControlServer.hpp`)
in WebSocket-only mode: any first bytes other than `GET ` close the connection.
Limits live in `ControlServerConfig`:

- **Connections.** Over `maxConnections` a new connection is accepted and closed at once.
  A failed accept (e.g. out of file descriptors) pauses `acceptRetryDelay` and is logged once per burst.
- **Deadlines.** First bytes within `sniffDeadline`. Checked on each tick.
- **Write queue.** A connection with more than `maxQueuedWriteBytes` queued (a client that does not read) is dropped.
- **WebSocket.** A `GET ` connection must send its whole header (max 8 KiB) within `sniffDeadline`;
  after the upgrade the write cap still applies. A text message over the datagram limit closes with 1009.
- **Stop.** After `stop()` pending timer and accept handlers do nothing.
- **Frame ids.** `SessionTableV2` (`lib/src/server/v2/SessionTableV2.hpp`) keeps a client's highest
  frame ids per client id across sessions; a REGISTER with a new `instance` clears them.

## Web clients

Browsers connect to `ws://host:controlPort/raptor` (the UDP control port number, on TCP) and send one
protocol frame per text message, without the trailing LF.
Fragmented messages are not supported by design (the server closes with 1003); send each frame as one message. Sessions behave exactly as over UDP.
[`tools/ws-test.html`](../tools/ws-test.html) is a small page to try it: open it, connect, send a line, read the replies.
Origin is only logged: browsers on any site can reach the WS endpoint (an Origin allowlist is not implemented yet).
The WebSocket code is `lib/src/control/WebSocket.{hpp,cpp}`; the rules are in [docs/protocol](protocol/README.md).

## Server commands

`ServerCommandsV2` (`lib/src/server/v2/ServerCommandsV2.hpp`) answers the v2 requests and sends
the server's own:

- **Sessions.** REGISTER, PING and BYE; a request from a new peer address moves the session
  (logged as `client <name>: moved <old> -> <new>`) and the mix follows at once.
- **Key state.** JOIN/LEAVE, TALK/TALK-STOP and SET-LISTEN-VOLUME, with the frame id and slot
  rules of the spec; every answer carries the client's full key state (`keysRev`, `keys`).
- **Admin changes.** `setAdminHear`, `setAdminTalk`, `stopAdminTalkAll` and `setAdminListenVolume`
  write the state at once, then send the state command until answered. A target talk waits
  while the all-targets TALK-STOP is pending. No UI yet.
- **Config.** RELOAD, ADD-KEY and REMOVE-KEY edit or reload `server.hcl` and send CONF-CHG to
  every session. If REMOVE-KEY cannot write the state, `server.hcl` is put back and the answer is 500.
- **TALKERS.** Sent to every session whose list changed, also when a client goes on- or offline.
- **ALARM.** Forwarded to the target's session; the sender gets 0 without waiting.
- **SET-VOLUME/SET-GAIN.** `sendSetVolume`/`sendSetGain` send once (not retried).

`ServerCoreV2` (`lib/src/server/v2/ServerCoreV2.hpp`) turns the sessions and the mix rules
(`RoutingV2`) into mix graph changes; `ServerAppV2` wires it all together.
