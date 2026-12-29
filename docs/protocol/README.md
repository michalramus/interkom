# RAPTOR control protocol, version 1

The control channel between interkom clients and the server: registration,
keep-alive, mute/deaf, config, talk and attention. Audio itself travels as RTP
over UDP and is not part of this protocol.

- [commands.md](commands.md): every command with its arguments, codes and examples.
- [sequences.md](sequences.md): sequence diagrams of the main flows.

Contents: [Transport](#transport), [Frame](#frame), [Value types](#value-types),
[Nested values](#nested-values), [Codes](#codes), [Classes and ids](#classes-and-ids),
[Connection lifecycle](#connection-lifecycle), [RTP rules](#rtp-rules),
[Retried commands](#retried-commands), [Open questions](#open-questions).

Words: **side** = client or server. **Request** = a frame that asks the other
side to do something. **Response** = the answer to exactly one request.
"MUST", "MUST NOT" and "MAY" are used as in RFC 2119.

## Transport

- One TCP port on the server. Desktop and hardware clients use raw TCP.
- A WebSocket on the same port, for web clients. The server tells the two
  apart by the first bytes of a new connection:
  - `GET ` starts an HTTP/1.1 request: the server performs the WebSocket
    upgrade (RFC 6455) on request target `/raptor`, optionally with a query string
    (`/raptor?...`); any other target gets HTTP `404` and the connection is closed.
  - `RAPTOR:` starts a raw connection: the bytes are already the first frame.
  - The server compares bytes as they arrive; as soon as they cannot be the
    start of either prefix, it closes the connection.
- Raw TCP: frames are lines, each ending with one LF (`\n`, 0x0A).
- WebSocket: see [WebSocket](#websocket).
- Everything is UTF-8. Invalid UTF-8 is a bad frame (400).

### WebSocket

- Text messages only; a binary message closes the connection (status 1003).
- Text must be valid UTF-8; otherwise the receiver closes with 1007.
- One frame per message, without the trailing LF; a receiver strips one
  trailing `\r\n` or `\n`. Any other CR or LF inside a message is a bad frame (400).
- Fragmentation is not supported, by design: a fragmented message (FIN clear or a
  continuation frame) closes the connection with 1003. Clients must send each frame as one message.
- A message over 65536 bytes: the receiver closes with 1009.
- Ping and pong as in RFC 6455; the close handshake is the normal one.
  A close payload is empty or a 2-byte code plus a UTF-8 reason; the code must be
  1000-1003, 1007-1011 or 3000-4999, else the receiver closes with 1002. A valid code is echoed.
- HTTP upgrade failures: a target other than `/raptor` gets HTTP `404`; a
  malformed upgrade request gets HTTP `400` (`Sec-WebSocket-Key` must be base64 of 16 bytes;
  a duplicate `Sec-WebSocket-Key` or `Sec-WebSocket-Version` header is malformed);
  a version other than 13 gets HTTP `426` with `Sec-WebSocket-Version: 13`. The server then
  closes the connection and ignores any further input. Bytes that match neither prefix close it silently.
- The `Origin` header is logged, not checked (see [Control server](../control-server.md#web-clients)).

## Frame

```
RAPTOR:<version>:<frame-id>|<NAME>-<class>-<id>-<argc>~key:value~key:value
RAPTOR:<version>:<frame-id>|<code>~<NAME>-<class>-<id>-<argc>~key:value
```

The first line is a request, the second a response. After `|`, a request starts
with a letter (the command name), a response with a digit (the code).

```
RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
RAPTOR:1:1|0~REGISTER-1-1-0
```

### Grammar (ABNF, RFC 5234)

```abnf
frame     = prefix "|" ( request / response ) LF   ; no LF on WebSocket
prefix    = "RAPTOR:" version ":" frame-id
version   = number                  ; 1
frame-id  = number                  ; 0..4294967295
request   = name args
response  = code "~" name args
code      = number                  ; see Codes
name      = command "-" class "-" id "-" argc
command   = word *( "-" word )      ; e.g. SEND-TO, CONF-CHG
word      = UPPER *( UPPER / DIGIT )
class     = number
id        = number
argc      = number                  ; number of args that follow
args      = *( "~" key ":" value )
key       = 1*( ALPHA / DIGIT / "." / "_" / "-" )
value     = *( vchar / escape )
vchar     = <any UTF-8 character except "|" "~" ":" "\" CR LF>
escape    = "\" ( "\" / "p" / "w" / "c" / "n" / "r" )
number    = "0" / ( %x31-39 *DIGIT ) ; decimal, no sign, no leading zeros, fits uint32
UPPER     = %x41-5A                 ; A-Z
```

Parsing rules:

1. Split the frame at the first `|` into prefix and body.
2. Body: split at every `~`. A request's first token is the name; a
   response's first token is the code and the second the name. The remaining
   tokens are the args.
3. Name: split at `-` from the right. The last three parts are argc, id and
   class; the rest, joined with `-`, is the command (so `CONF-CHG-3-1-0` is
   `CONF-CHG`, class 3, id 1, argc 0).
4. Arg: split at its only `:` into key and value, then unescape the value.
5. argc MUST equal the number of args. Keys MUST be unique within a frame.
6. The command is identified by class and id, see
   [Classes and ids](#classes-and-ids). A class/id pair that is not listed
   there is unknown (501, even if the class is known). A known pair whose name
   differs from the listed one is a bad frame (400).
7. Args may come in any order. Receivers MUST ignore keys they do not know.

Any other violation is a bad frame (400). Because separators inside values are always
escaped, a raw frame contains `|`, `~` and `:` only as separators.

### Escaping

Applies to values. Keys use a restricted character set and are never escaped.

| Character | Escape |
|---|---|
| `\` | `\\` |
| `\|` | `\p` |
| `~` | `\w` |
| `:` | `\c` |
| LF | `\n` |
| CR | `\r` |

Any other character after `\` is a bad frame (400). Example: the group name
`Stage: left|right` travels as `name:Stage\c left\pright`.

### Limits

- A frame is at most 65536 bytes, LF included. A receiver that sees a longer
  line discards it up to the next LF and answers 413 with frame id 0.
- Values may be empty (`group:` is a group arg with an empty value, not an
  absent arg).

### Frame ids

- Each side numbers the requests it sends: 1, 2, 3, ..., wrapping from
  4294967295 back to 1. The two counters are independent.
- The server's counter restarts on every connection. The client's counter is
  monotonic for the client process lifetime: it is NOT reset on reconnect or
  re-register. If the counter would wrap, the client picks a new `instance` and
  re-registers before continuing (the server then clears its stored ids); this
  is practically unreachable.
- Conflicts of MUTE/UNMUTE/DEAF/UNDEAF are decided by the client frame id (see
  [Client and server commands that cross](#client-and-server-commands-that-cross)).
  The server keeps, in memory only, per client id the REGISTER `instance` and,
  per (state kind, group), the highest client frame id it applied. A REGISTER
  with a different `instance` clears these numbers (client restarted).
- A response carries the frame id of its request. A response with an id the
  receiver has no pending request for is ignored.
- Frame id 0 is never used by a request. It marks a response to a line whose
  frame id could not be read.
- A side MAY send more requests before earlier responses arrive. Responses are
  matched by frame id, not by order.

### Responses

- Every request gets exactly one response. Responses are never answered.
- The response name repeats the request's command, class and id; its argc counts
  the response's own args.
- A `0` response has no args unless [commands.md](commands.md) lists some.
- A non-zero response MAY carry `error:<text>`, a human-readable message.
- If the request name could not be parsed, the response name is
  `ERROR-0-0-<argc>` (class 0, id 0, see [Classes and ids](#classes-and-ids)).
- A request without a response for 5 s means the connection is broken (see
  [Lifecycle](#connection-lifecycle)).

### Versions

- The request prefix carries the sender's version. A receiver that does not
  support it answers 505.
- A response prefix carries the server's highest supported version, which may
  differ from the request's. Receivers MUST accept it.
- The REGISTER 0 response and every 505 response add the arg
  `versions:<comma list>` with all versions the server supports.
- After a 505 to REGISTER the client surfaces the error and retries
  registration every 60 s, not faster. It MAY pick a version from `versions`.

No ACK command exists: every request is answered over reliable TCP, so the
response is the acknowledgement.

## Value types

| Type | Format |
|---|---|
| uint | `number` from the grammar |
| bool | `0` or `1` |
| enum | one of the listed lowercase tokens |
| uuid | lowercase canonical form, 36 characters: `3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13` |
| gid | group id: 1 to 32 of `a-z 0-9 _ -`, set in the server config |
| text | any UTF-8, escaped |
| list | items separated by `,`, no spaces; empty value = empty list; items are uint, uuid or gid, never text |
| percent | uint 0..200; 100 = unity, 0 = silent |

## Nested values

A nested structure (the client config) travels as flat args:

- The key is the path joined with `.`: `audio.sampleRate:12000`.
- A list of scalars is one key with a list value: `jitter.depthLevelsChunks:2,4,10,40`.
- A set of records is a list key with the ids, plus one key per record field:
  `groups:stage,foh`, `groups.stage.name:Stage`, `groups.foh.mute:1`.

A new config field is a new key; the grammar does not change. A receiver uses
its own default for a key it does not get.

## Codes

Modeled on HTTP. 1xx-3xx are unused. A receiver that gets an unknown code
treats it by its hundreds: 4xx = the request was wrong, 5xx = the receiver
failed.

| Code | Meaning | Sent when |
|---|---|---|
| 0 | OK | done |
| 400 | Bad frame | grammar, escaping, argc, duplicate key, invalid UTF-8, known class/id with another name |
| 403 | Forbidden | a client unknown to the server config used SEND-TO, ALARM or RELOAD |
| 404 | Not found | group or client id not in the config, or the client is not a member of the group |
| 409 | Conflict | REGISTER: the SSRC is used by a session of another client id |
| 413 | Frame too long | line over 65536 bytes |
| 422 | Invalid argument | required arg missing, wrong type, out of range, wrong combination |
| 440 | No session | no session for this connection: it never registered, or its session ended |
| 460 | Config invalid | RELOAD: the config file does not load; the old config stays |
| 480 | Target offline | ALARM: the target client is not connected (including a configured client that never connected) |
| 500 | Internal error | unexpected failure on the receiver |
| 501 | Unknown command | class/id pair not known (also a known class with an unknown id), or not accepted in this direction |
| 505 | Version not supported | prefix version is not 1; the response carries `versions`; the receiver closes the connection after it |

## Classes and ids

C = client, S = server. "Session" = the sender must be registered on this
connection, otherwise 440.

| Class | Id | Command | Direction | Session | Retried |
|---|---|---|---|---|---|
| 0 | 0 | ERROR | response name only, never a request | | |
| 1 session | 1 | REGISTER | C→S | no | |
| | 2 | PING | C→S | yes | |
| | 3 | BYE | both | yes | |
| 2 audio state | 1 | SET-VOLUME | S→C | | |
| | 2 | SET-GAIN | S→C | | |
| | 3-4 | reserved | | | |
| | 5 | MUTE | both | yes | yes |
| | 6 | UNMUTE | both | yes | yes |
| | 7 | DEAF | both | yes | yes |
| | 8 | UNDEAF | both | yes | yes |
| 3 config | 1 | CONF-CHG | S→C | | |
| | 2 | RELOAD | C→S | no | |
| 4 talk/attention | 1 | SEND-TO | C→S | yes | yes |
| | 2 | SEND-STOP | C→S | yes | yes |
| | 3 | ALARM | both | yes | |
| 9 admin | | reserved | | | |

The server sends commands only to registered connections. Reserved for class 9
(admin panel, later): reading and editing the config, and an event "unknown
client connected". Classes 5-8 and 10 and up are free.

## Connection lifecycle

Client:

1. Connects to the server's TCP port. If that fails, it tries again every 1 s.
2. Sends REGISTER first. Its response carries the server RTP port
   (`serverRtpPort`) and the full effective config.
3. Sends PING every `ping.intervalMs` (1000), forever.
4. The connection is broken when TCP fails, when a request gets no response for
   5 s, when a response is 440, or when the server sends BYE. Then the client
   closes the connection and goes back to step 1. After a 505 it waits 60 s
   instead (see [Versions](#versions)).
5. After a new REGISTER it keeps its pending retried commands and resolves
   them against the new config (see [Retried commands](#retried-commands)).
   It re-sends an active SEND-TO if its user still holds it: the server
   forgets the talk state with the old session.
6. On shutdown it sends BYE and closes after the response (or after 5 s).

Server:

- REGISTER creates a session in memory: client id, SSRC, TCP peer IP, fixed
  `rtpPort` if sent, connection, last PING time, SEND-TO state. Nothing
  of it is written to the DB except an unknown client id. An SSRC held by
  a session of another client id is refused with 409 before anything is created.
- The session is bound to the client id, not to the socket. A TCP close
  without BYE keeps the session, its SSRC and its RTP sending until the client
  registers again or 5 minutes pass without PING.
- A REGISTER with a client id that already has a session replaces it: the old
  SSRC is forgotten (RTP reset), its SEND-TO is dropped, its pending retried
  commands are dropped, and its old connection, if still open, is closed.
- Only BYE from the client or 5 minutes without PING end a session (RTP reset,
  connection closed if open). The server's pending slots end with it.
- RTP packets with an SSRC that no session holds are dropped.

Known limitation: two devices with the same client id (a cloned config) replace
each other on every REGISTER and fight over the session. The newer REGISTER
wins; the server logs each replacement.

## RTP rules

- One server UDP port for all clients, sent as `serverRtpPort` in the REGISTER
  response. The server tells clients apart by SSRC.
- A client sends its audio and keepalives from one UDP socket and receives its
  mix on the same socket.
- A client sends RTP audio only while it is unmuted in at least one of its
  groups or has an active SEND-TO.
- The server sends no RTP to a client that has nothing to hear (deaf in all
  its groups and no direct SEND-TO aimed at it). The client treats the missing
  packets as silence, not loss.

### Where the server sends a client's mix

- **Learned port** (default, REGISTER without `rtpPort`): symmetric RTP. The
  server sends the mix to the source address and port of the client's latest
  accepted RTP packet, audio or keepalive, and follows it when it changes (a
  NAT that picks a new port). Until the first packet arrives the server sends
  that client nothing.
- **Fixed port** (REGISTER with `rtpPort`, client.hcl `fixedRtpPort = true`):
  the server sends to the TCP peer IP and `rtpPort`, and never learns from RTP.
- In both modes the server accepts a client's RTP only from the IP of that
  client's TCP control connection. A packet with the client's SSRC from any
  other IP is dropped, counted (`rejected-source` in the server stats) and
  never changes where the mix goes. The source port is free.
- The client MUST send RTP from the same local IP as its TCP control connection
  and to the same server IP it connected to (watch dual-stack and IPv6 privacy
  addresses, which may pick another source IP).

### Keepalive

A keepalive is an RTP packet without payload. The client sends one right after
its REGISTER succeeds and then every 5 s while it sends no audio (also while
muted). It keeps the NAT mapping open and tells the server where to send.

- RTP version 2, no padding, no extension, no CSRC: exactly the 12-byte header.
- SSRC: the client's SSRC from REGISTER.
- Payload type: the same as the client's audio (96, L16).
- Marker: 0.
- Sequence number: the client's audio sequence counter, incremented by one per
  keepalive as for any packet.
- Timestamp: the timestamp the client's next audio packet would carry.
- The server never feeds a keepalive to the jitter buffer: it is neither audio
  nor loss. The first audio packet after keepalives starts a talkspurt
  (marker 1), as after any silence.

## Retried commands

MUTE, UNMUTE, DEAF, UNDEAF, SEND-TO and SEND-STOP set a state. Their sender
repeats the request every 1 s, each time with a new frame id, until a response
to any of the attempts arrives.

- 0 confirms the state. A non-zero code ends the retries as failed.
- Slots: per state (mute = MUTE/UNMUTE, deaf = DEAF/UNDEAF) one slot per group
  plus one all-groups slot; one slot for send (SEND-TO/SEND-STOP). A slot holds
  the newest unconfirmed command; only responses to its attempts count.
- A newer command replaces every older slot of its state that it overlaps:
  - a command without `group` (all groups) replaces all slots of its state;
  - a command with `group` g first turns a pending all-groups slot into one
    slot per group the sender has, with the same command, then replaces slot g.
- Pending state wins on the client: while a slot is pending, server-sent state
  for the groups it covers (REGISTER response, CONF-CHG) does not override the
  client's value; the retry continues and the server's response settles it. Likewise a
  pending send slot decides the client's talk state.
- Client reconnect: after the new REGISTER response the client drops mute/deaf
  slots whose group is not in its `groups` (all-groups slots stay), keeps the
  send slot, and resends the rest. A 404 to a SEND-TO makes the client clear
  its talk state and show it.
- Server: pending slots end with the session.

The requests are idempotent: receiving one twice is harmless.

### Client and server commands that cross

The C→S command with the highest client frame id wins, because commands can
arrive out of order (retries, reconnects, an old connection still delivering).
The server's DB holds the result and both ends converge to it.

- A C→S MUTE/UNMUTE/DEAF/UNDEAF command is checked in this order: (a) session
  and known-client checks; (b) a named group that is unknown or not a member
  gives 404 for the whole command and nothing is stored; (c) per covered group,
  a frame id lower than the stored highest one of that kind skips the group,
  otherwise the command is applied and its frame id stored; (d) the server
  answers 0 with the current state, as for every response below. A command
  without `group` covers only the client's current member groups.
- An applied command stores its frame id for the groups it covers.
- S→C changes always apply at the server (the server is master) and do not
  change the stored client frame ids.
- Every response to a C→S mute/deaf command, 0 or an error code, carries the
  server's resulting state of that kind for all the client's groups. The client
  drops the slot and adopts that state for every group not covered by another
  still-pending slot.
- Server, on a C→S mute/deaf command while its own S→C slot overlapping it is
  pending: applies the client's command for the groups it is not ignored for,
  answers 0 and drops its slot.
- Client, on an S→C mute/deaf command: applies it for the groups its own
  pending slots do not cover and answers 0. Covered groups keep the client's
  value until the response to its own command arrives.

A pending client slot outranks S→C changes that arrive while it is pending:
each retry carries a new, higher frame id, so the client's latest intent wins
over a server change made before the client's command was confirmed. Server
changes made after the confirmation stick.

An S→C command the server sent before it received the client's command is
partly ignored by the client (covered groups) and replaced at the server. One
the server sent after answering the client's command reaches the client after
that answer, when no slot is left, so the client applies it.
See [sequences.md](sequences.md#crossing-mute).

## Open questions

- Web client audio: browsers cannot send raw UDP RTP; transport for web audio is
  not defined yet.
