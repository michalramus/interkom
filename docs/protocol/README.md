# RAPTOR control protocol, version 2

The control channel between interkom clients and the server: registration,
keep-alive, hear/talk state per key, config and attention. Audio travels as RTP
over UDP and is not part of this protocol.

Version 2 replaces version 1 completely. There is no compatibility: a v2 server
answers every v1 frame with 505, and v1 commands (MUTE, UNMUTE, DEAF, UNDEAF,
SEND-TO, SEND-STOP, `exclusive`) no longer exist.

- [commands.md](commands.md): every command with its arguments, codes and examples.
- [sequences.md](sequences.md): sequence diagrams of the main flows.

Contents: [Transport](#transport), [Frame](#frame), [Value types](#value-types),
[Nested values](#nested-values), [Names and targets](#names-and-targets),
[Codes](#codes), [Classes and ids](#classes-and-ids), [Delivery](#delivery),
[Session lifecycle](#session-lifecycle), [Mix rules](#mix-rules),
[RTP rules](#rtp-rules), [State commands](#state-commands),
[Key revision](#key-revision),
[Open questions](#open-questions).

Words: **side** = client or server. **Request** = a frame that asks the other
side to do something. **Response** = the answer to exactly one request.
**Peer address** = the IP and UDP port a side's control datagrams come from.
**Session** = the server's record of one registered client, keyed by
`clientId` and `instance`.
**Key** = one entry of a client's key list: a group or client it can hear and
talk to. "MUST", "MUST NOT" and "MAY" are used as in RFC 2119.

## Transport

- **UDP** on `controlPort` (default 7700). Desktop and hardware clients use it.
  One frame per datagram. A trailing LF is optional; a receiver strips one
  trailing `\n` or `\r\n`. Any other CR or LF in a datagram is a bad frame (400).
- **WebSocket** on TCP port `controlPort` (the same number), for browsers. The TCP
  port carries only WebSocket: the first bytes MUST be an HTTP/1.1 `GET`
  request, otherwise the server closes the connection silently. See
  [WebSocket](#websocket).
- A datagram or WebSocket message carries at most 8192 bytes. IP fragmentation
  is allowed; a lost fragment loses the whole datagram, which
  [Delivery](#delivery) covers.
- IPv4 only: control and RTP addresses are IPv4.
- Everything is UTF-8. Invalid UTF-8 is a bad frame (400).
- A UDP datagram that does not start with `RAPTOR:` is dropped without a response.

A client sends all its control datagrams from one UDP socket and receives on
it. The server answers a request to the datagram's source address and sends its
own requests to the session's peer address (symmetric, NAT friendly). The peer
address follows the client when it changes, see
[Session lifecycle](#session-lifecycle).

### WebSocket

- Upgrade (RFC 6455) on request target `/raptor`, optionally with a query
  string (`/raptor?...`).
- HTTP upgrade failures: a target other than `/raptor` gets HTTP `404`; a
  malformed upgrade request gets HTTP `400` (`Sec-WebSocket-Key` must be base64
  of 16 bytes; a duplicate `Sec-WebSocket-Key` or `Sec-WebSocket-Version` header
  is malformed); a version other than 13 gets HTTP `426` with
  `Sec-WebSocket-Version: 13`. The server then closes the connection and ignores
  any further input.
- Text messages only; a binary message closes the connection (status 1003).
- Text must be valid UTF-8; otherwise the receiver closes with 1007.
- One frame per message, without the trailing LF; a receiver strips one
  trailing `\r\n` or `\n`. Any other CR or LF inside a message is a bad frame (400).
- Fragmentation is not supported, by design: a fragmented message (FIN clear or
  a continuation frame) closes the connection with 1003.
- A message over 8192 bytes: the receiver closes with 1009.
- Ping and pong as in RFC 6455; the close handshake is the normal one. A close
  payload is empty or a 2-byte code plus a UTF-8 reason; the code must be
  1000-1003, 1007-1011 or 3000-4999, else the receiver closes with 1002. A valid
  code is echoed.
- The `Origin` header is logged, not checked.
- The connection is the peer address. A new connection is a new peer address:
  a request on it with a live session's `clientId` and `instance` moves the
  session there, as on UDP (same frame id rule).
- All other rules (frames, delivery, cache, sessions) are the same as on UDP. A
  WebSocket sender need not resend with the same frame id, since TCP does not
  lose frames.

## Frame

```
RAPTOR:<version>:<frame-id>|<NAME>-<class>-<id>-<argc>~key:value~key:value
RAPTOR:<version>:<frame-id>|<code>~<NAME>-<class>-<id>-<argc>~key:value
```

The first line is a request, the second a response. After `|`, a request starts
with a letter (the command name), a response with a digit (the code).

```
RAPTOR:2:2|PING-1-2-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:2|0~PING-1-2-0
```

### Grammar (ABNF, RFC 5234)

```abnf
frame     = prefix "|" ( request / response ) [ [ CR ] LF ]
prefix    = "RAPTOR:" version ":" frame-id
version   = number                  ; 2
frame-id  = number                  ; 0..4294967295
request   = name args
response  = code "~" name args
code      = number                  ; see Codes
name      = command "-" class "-" id "-" argc
command   = word *( "-" word )      ; e.g. TALK-STOP, CONF-CHG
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

1. Strip one trailing LF or CR LF. Split the frame at the first `|` into prefix
   and body.
2. Body: split at every `~`. A request's first token is the name; a
   response's first token is the code and the second the name. The remaining
   tokens are the args.
3. Name: split at `-` from the right. The last three parts are argc, id and
   class; the rest, joined with `-`, is the command (so `TALK-STOP-2-4-0` is
   `TALK-STOP`, class 2, id 4, argc 0).
4. Arg: split at its only `:` into key and value, then unescape the value.
5. argc MUST equal the number of args. Keys MUST be unique within a frame.
6. The command is identified by class and id, see
   [Classes and ids](#classes-and-ids). A class/id pair that is not listed
   there is unknown (501, even if the class is known). A known pair whose name
   differs from the listed one is a bad frame (400).
7. Args may come in any order. Receivers MUST ignore keys they do not know.

Any other violation is a bad frame (400). Because separators inside values are
always escaped, a raw frame contains `|`, `~` and `:` only as separators.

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
`Stage: left|right` travels as `target:Stage\c left\pright`.

### Limits

- A frame is at most 8192 bytes, trailing LF included. A UDP receiver reads
  with a larger buffer; a longer datagram is answered with 413 and frame id 0.
  Senders MUST NOT build longer frames.
- When it loads a config the server checks the worst case for every client, in
  escaped bytes. The config is refused (460) if either frame is over 8192 bytes:
  - a key state frame with all client config keys, every group and every other
    client as a key (this covers every adhoc key too, a target has one key),
    `serverRtpPort`, `versions`, `keysRev` and a `target` and `volume` arg,
    every uint at 10 digits; error responses are covered too (an empty `error` arg);
  - a TALKERS frame with a record for every other client, each in its larger
    form (`via:group` with the longest group name, or `via:direct`).
- The server shortens an `error` text so its frame fits; the check above counts the `error` arg with an empty text.
- Values may be empty (`name:` is an arg with an empty value, not an absent arg).

### Frame ids

- Each side numbers the requests it sends: 1, 2, 3, ... Frame id 0 is never
  used by a request; it marks a response to a frame whose id could not be read.
- The client's counter is monotonic for the client process lifetime: it is NOT
  reset on re-register. If it would wrap, the client picks a new `instance` and
  registers again before continuing.
- The server's counter is monotonic for the server process lifetime. If it would
  wrap, the server ends all sessions (they get 440 and register again). Both
  cases are practically unreachable.
- A response carries the frame id of its request. A response with an id the
  receiver has no pending request for is ignored.
- A side MAY send more requests before earlier responses arrive. Responses are
  matched by frame id, not by order.
- Conflicts of state commands are decided by the client frame id, see
  [State commands](#state-commands).

### Responses

- Every request gets exactly one response (a duplicate gets the same response
  again, see [Duplicate requests](#duplicate-requests)). Responses are never
  answered.
- The response name repeats the request's command, class and id; its argc
  counts the response's own args.
- A `0` response has no args unless [commands.md](commands.md) lists some.
- A non-zero response MAY carry `error:<text>`, a human-readable message.
- If the request name could not be parsed, the response name is
  `ERROR-0-0-<argc>` (class 0, id 0).
- A response carries the full current state of what the request changed (e.g.
  the client's key list), so a lost or reordered earlier response does no harm.

### Versions

- The request prefix carries the sender's version. A receiver that does not
  support it answers 505. This server supports only version 2.
- A response prefix carries the server's highest supported version, which may
  differ from the request's. Receivers MUST accept it.
- The REGISTER 0 response and every 505 response add the arg
  `versions:<comma list>` with all versions the server supports.
- After a 505 to REGISTER the client surfaces the error and retries
  registration every 60 s, not faster.

## Value types

| Type | Format |
|---|---|
| uint | `number` from the grammar |
| bool | `0` or `1` |
| enum | one of the listed lowercase tokens |
| uuid | lowercase canonical form, 36 characters: `3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13` |
| name | a group or client name from the server config: 1 to 64 UTF-8 characters, no `,`, no control characters (U+0000-U+001F, U+007F); compared exactly (case-sensitive); escaped like text |
| text | any UTF-8, escaped |
| list | items separated by `,`, not trimmed; empty value = empty list; items are uint or name, never text |
| percent | uint 0..200; 100 = unity, 0 = silent |

## Nested values

A nested structure travels as flat args:

- The key is the path joined with `.`: `audio.sampleRate:12000`.
- A list of scalars is one key with a list value: `jitter.depthLevelsChunks:2,4,10,40`.
- An ordered list of records is a key with the record count (uint), plus one
  key per record field, numbered from 1: `keys:2`, `keys.1.target:Stage`,
  `keys.2.target:Ben`. Names never appear inside keys.

A new field is a new key; the grammar does not change. A receiver uses its own
default for a key it does not get.

## Names and targets

- Groups and clients are identified by their name everywhere. The only id on
  the wire is REGISTER `clientId`: it binds a device (a beltpack, a desktop
  install) to a configured client.
- Names are unique across all groups and clients of the server config. A
  `target` arg resolves to the one group or client with exactly that name; no
  match is 404. Its kind (group or client) follows from the config.
- A client with a REGISTER `clientId` not in the config is an **unknown client**:
  it has no name and no keys, and cannot be a target.
- Renaming a group or client in the config is a remove plus an add: state and
  keys under the old name are dropped on reload.

## Codes

Modeled on HTTP. 1xx-3xx are unused. A receiver that gets an unknown code treats
it by its hundreds: 4xx = the request was wrong, 5xx = the receiver failed.

| Code | Meaning | Sent when |
|---|---|---|
| 0 | OK | done |
| 400 | Bad frame | grammar, escaping, argc, duplicate key, invalid UTF-8, CR/LF inside, known class/id with another name |
| 403 | Forbidden | an unknown client used a command that needs a name (JOIN, LEAVE, TALK, TALK-STOP, SET-LISTEN-VOLUME, ADD-KEY, REMOVE-KEY, ALARM) |
| 404 | Not found | `target` is no group or client name; SET-LISTEN-VOLUME on a target that is not a key; REMOVE-KEY on a target that is not a configured key |
| 409 | Conflict | REGISTER: the SSRC is used by a session of another client; ADD-KEY: already a configured key |
| 413 | Frame too long | frame over 8192 bytes |
| 422 | Invalid argument | required arg missing, wrong type, out of range, target is the sender, target of the wrong kind |
| 440 | No session | `clientId` and `instance` name no live session: it never registered, its session ended, or it registered with another `instance` |
| 460 | Config invalid | RELOAD, ADD-KEY, REMOVE-KEY: the config does not load or validate (also over the frame limit, see [Limits](#limits)); the old config stays |
| 480 | Target offline | ALARM: the target client has no session |
| 500 | Internal error | unexpected failure on the receiver, e.g. writing a file |
| 501 | Unknown command | class/id pair not known, or not accepted in this direction |
| 505 | Version not supported | prefix version is not 2; the response carries `versions` |

## Classes and ids

C = client, S = server. "Session" = a C→S request carries `clientId` and
`instance` of a live session, otherwise 440 (see
[Session lifecycle](#session-lifecycle)). Delivery: see [Delivery](#delivery).

| Class | Id | Command | Direction | Session | Delivery |
|---|---|---|---|---|---|
| 0 | 0 | ERROR | response name only, never a request | | |
| 1 session | 1 | REGISTER | C→S | no | resend |
| | 2 | PING | C→S | yes | once |
| | 3 | BYE | both | yes | resend |
| 2 keys | 1 | JOIN | both | yes | state |
| | 2 | LEAVE | both | yes | state |
| | 3 | TALK | both | yes | state |
| | 4 | TALK-STOP | both | yes | state |
| | 5 | SET-LISTEN-VOLUME | both | yes | state |
| | 6 | TALKERS | S→C | | latest |
| 3 config | 1 | CONF-CHG | S→C | | latest |
| | 2 | RELOAD | C→S | no | resend |
| | 3 | ADD-KEY | C→S | yes | resend |
| | 4 | REMOVE-KEY | C→S | yes | resend |
| 4 device | 1 | SET-VOLUME | S→C | | resend |
| | 2 | SET-GAIN | S→C | | resend |
| | 3 | ALARM | both | yes | resend |
| 9 admin | | reserved | | | |

The server sends commands only to clients with a session. Class 9 is reserved
for the admin panel (later). Classes 5-8 and 10 and up are free.

## Delivery

UDP may lose, duplicate and reorder datagrams. Every request has one of four
delivery modes:

| Mode | Sender behaviour |
|---|---|
| once | sent once; no response within 5 s counts as lost. PING: the next PING is the retry. |
| resend | resent with the **same** frame id every 1 s until a response arrives; no response within 5 s of the first send fails the request. REGISTER then starts over with a new frame id. |
| state | resent every 1 s with a **new** frame id until a response to any attempt arrives, without time limit; see [State commands](#state-commands). |
| latest | S→C full-state message, resent with the same frame id every 1 s until answered, as long as the session lives. A newer message of the same command replaces the pending one (new frame id). The client applies one only if its frame id is higher than the last applied one of that command since its latest REGISTER response. It answers 0 also to one it skips as old. |

### Duplicate requests

Both sides keep a **response cache** of the responses they sent. The server keys
it by (`clientId`, `instance`, frame id) for every request that carries them,
REGISTER included, and by (peer address, frame id) only for requests without
them (RELOAD without ids, frames whose `clientId` and `instance` could not be
read). The client keys it by frame id.

- A request whose key is in the cache is answered with the cached response,
  byte for byte, and is NOT applied again.
- A duplicate that arrives while the first copy is still being handled is dropped
  without a response; the sender's next resend gets the cached answer.
- An entry lives 10 s after its response was sent (twice the 5 s resend window).
  The cache is bounded to 64 entries per session (per peer address for
  requests without ids), dropping the oldest first.
- A REGISTER with a new `instance` clears that client's entries before the cache
  lookup (the restarted client reuses frame ids).
- Responses to frames whose id could not be read (frame id 0) are not cached.

## Session lifecycle

Client:

1. Sends REGISTER to the server's `controlPort` (resend; after 5 s without
   response a new REGISTER, forever). Its response carries `serverRtpPort` and
   the full config and key state.
2. Sends PING every `ping.intervalMs` (default 1000), forever.
3. No response to any request for 5 s: the client is **offline** (it shows
   it) but changes nothing else: it keeps pinging and retrying. The next
   response makes it online again; it then sends an RTP keepalive at once.
   Out of range and back needs no new REGISTER.
4. A 440 to any request, or a BYE from the server: the client registers again.
   Its state commands keep pending and are resolved against the new
   REGISTER response (see [State commands](#state-commands)). After a 505 it
   waits 60 s instead (see [Versions](#versions)).
5. On shutdown it sends BYE and stops after the response (or after 5 s).

Server:

- REGISTER creates a session in memory: client id, name, SSRC, peer address,
  fixed `rtpPort` if sent, `instance`, last datagram time. Hear, talk and volume
  per key live in the state file and survive sessions and server restarts.
- The session is keyed by `clientId` and `instance`, not by peer address. Every
  C→S session request (PING included) carries both.
- A session request whose `clientId` and `instance` match a live session is
  handled normally. If it comes from another address than the session's peer
  address and its frame id is higher than the highest frame id already seen from
  that session, the server first moves the peer address there and logs it; SSRC,
  pending requests and frame ids stay. A NAT port change or a new IP after
  roaming therefore costs nothing. A delayed older datagram from an old address
  is answered but never moves the address back.
- Known risk: `clientId` and `instance` travel in cleartext, so anyone on the
  network who knows them can redirect a session. Accepted: the protocol is for a
  live environment and has no access control by design.
- No live session for that `clientId`, or another `instance`: 440.
- A REGISTER for a client id that already has a session replaces it: the old
  SSRC and peer address are forgotten (RTP reset), pending server requests to it
  are dropped. A REGISTER from a peer address that holds a session of another
  client id ends that session first.
- A session ends on BYE from the client or when no control datagram and no
  accepted RTP packet arrived for `sessionTimeoutS` (default 300). Its pending
  requests end with it. Hear and talk state stay in the state file; talk of a
  client without a session reaches nobody (no audio arrives).
- RTP packets with an SSRC that no session holds are dropped.

Known limitation: two devices with the same client id (a cloned config) replace
each other on every REGISTER. The newer REGISTER wins; the server logs each
replacement.

## Mix rules

Each listener L gets one mix:

- L hears a client T when T has talk on for a group that L has hear on (L's key of
  that group, configured or adhoc), or when T has talk on for L directly (T's key
  of L). A direct talk is heard unless L has a key of T with hear 0.
- A client key's hear only gates that client's direct talk to L; it does not
  make L hear T's talk to other targets.
- L never hears itself.
- T is mixed once, at the highest volume among the paths it reaches L by: L's
  key volume of each group it is heard through, and for a direct talk L's key
  volume of T (100 without such a key).
- A client is **online** at the server while any control or RTP datagram from
  it arrived within the last 5 s.
- While at least one online client talking directly to L is heard, every other
  source of L's mix is lowered by the server config `dimDb` (default -12 dB).
  Direct talkers are not lowered.
- A client sends mic audio only while it has talk on for at least one key;
  otherwise it sends keepalives.
- The server sends no RTP to a client that hears nobody at the moment. The
  client treats missing packets as silence, not loss.

TALKERS tells L who it hears by these rules, see [commands.md](commands.md#talkers-2-6-sc-latest).

## RTP rules

- One server UDP port for all clients' audio, sent as `serverRtpPort` in the
  REGISTER response. The server tells clients apart by SSRC.
- The server sends one RTP stream per listener (its mix). The client ignores
  the SSRC of incoming RTP and plays whatever arrives on its RTP port from the
  server IP and `serverRtpPort`.
- A client sends its audio and keepalives from one UDP socket (not the control
  socket) and receives its mix on the same socket.

### Where the server sends a client's mix

- **Learned port** (default, REGISTER without `rtpPort`): symmetric RTP. The
  server sends the mix to the source address and port of the client's latest
  accepted RTP packet, audio or keepalive, and follows it when it changes. Until
  the first packet arrives the server sends that client nothing.
- **Fixed port** (REGISTER with `rtpPort`, client.hcl `fixedRtpPort = true`):
  the server sends to the IP of the session's peer address and `rtpPort`, and
  never learns from RTP.
- After the peer address moves, both modes use its new IP. A learned port on
  another IP is dropped until the next accepted packet.
- In both modes an RTP packet is accepted only if its source IP equals the IP of
  the session's peer address. A packet with the client's SSRC from any other IP
  is dropped, counted (`rejected-source` in the server stats) and never changes
  where the mix goes. The source port is free.
- The client MUST send RTP from the same local IP as its control datagrams and to
  the same server IP.

### Keepalive

A keepalive is an RTP packet without payload. The client sends one right after
its REGISTER succeeds, right after it is online again, and then every 5 s
while it sends no audio. It keeps the NAT mapping open and tells the server
where to send.

- RTP version 2, no padding, no extension, no CSRC: exactly the 12-byte header.
- SSRC: the client's SSRC from REGISTER. Payload type: as the client's audio
  (96, L16). Marker: 0.
- Sequence number: the client's audio sequence counter, incremented by one per
  keepalive as for any packet.
- Timestamp: the timestamp the client's next audio packet would carry.
- The server never feeds a keepalive to the jitter buffer. The first audio
  packet after keepalives starts a talkspurt (marker 1).

## State commands

JOIN, LEAVE, TALK, TALK-STOP and SET-LISTEN-VOLUME set state of one key. They
travel in both directions with delivery mode **state**.

- **Kinds**: hear (JOIN/LEAVE), talk (TALK/TALK-STOP), volume
  (SET-LISTEN-VOLUME).
- 0 confirms the state. A non-zero code ends the retries as failed.
- **Slots**: the sender keeps per kind one slot per target, plus for talk one
  all-targets slot (TALK-STOP without `target`). A slot holds the newest
  unconfirmed command; only responses to its attempts count.
- A newer command replaces the older slot of the same kind and target. A
  TALK-STOP without `target` replaces all talk slots.
- A talk command with `target` while the all-targets slot is pending: the
  all-targets slot stays and is resent as TALK-STOP without `target` with new
  ids. The target slot waits and is sent only after the all-targets slot is
  confirmed.
- Pending state wins on the client: while a slot is pending, server-sent state
  for its target (REGISTER response, CONF-CHG, other responses) does not
  override the client's value; the retry continues and its response settles it.
- After a new REGISTER response the client drops slots whose target is no longer
  in `groups` or `clients`, keeps the rest and resends them.

### Client and server commands that cross

The C→S command with the highest client frame id wins, because commands can
arrive out of order (retries, an earlier datagram delayed). The server's state
file holds the result and both ends converge to it.

- The server keeps, in memory only, per client id: the REGISTER `instance` and,
  per (kind, target), the highest client frame id it applied, plus one
  all-targets id for talk. A REGISTER with a different `instance` clears them
  (client restarted).
- A C→S state command is checked in this order: (a) session and known client;
  (b) `target` resolves, else 404 and nothing is stored; (c) per covered target,
  a frame id lower than the stored one (for talk: the higher of the target's id
  and the all-targets id) skips the target, otherwise the command is applied and
  its frame id stored; (d) the server answers 0 with the current state.
- TALK-STOP without `target` covers every key with talk on and stores its id as
  the all-targets id, so a delayed older TALK cannot turn talk back on.
- S→C commands (admin) always apply at the server and do not change the stored
  client frame ids.
- Every response to a C→S state command, 0 or an error code after (a), carries
  the client's full key state (`keysRev`, `keys`). The client drops the slot and
  adopts that state (see [Key revision](#key-revision)).
- Server, on a C→S command while its own S→C slot for the same kind and target
  is pending: if it applies the client's command, it drops its slot; if it skips
  the command as older, its slot stays pending. It answers 0 either way.
- Client, on an S→C state command: applies it unless its own pending slot covers
  that kind and target, and answers 0 either way.

A pending client slot outranks S→C changes that arrive while it is pending: each
retry carries a new, higher frame id, so the client's latest intent wins over a
server change made before the client's command was confirmed. Server changes
made after the confirmation stick. See
[sequences.md](sequences.md#crossing-admin-leave-and-client-join).

### Key revision

Key state can arrive out of order (a delayed response, a CONF-CHG and an S→C
state command in flight together). `keysRev` orders it.

- Server: per client id, in memory, a uint `keysRev`. It is set to 1 when the
  client registers with an `instance` other than the stored one (also the first
  time after server start) and goes up by 1 on every change of the client's key
  state.
- Every message with key state carries `keysRev`: REGISTER, ADD-KEY, REMOVE-KEY
  and state command responses, S→C state commands, CONF-CHG.
- Client: it applies key state only if its `keysRev` is higher than the last
  applied one. A REGISTER response is always applied and sets the last applied
  value. The applied state is the server view; the client shows it with its
  pending slots on top.
- A response clears its slot whatever its `keysRev`.

## Open questions

- Web client audio: browsers cannot send raw UDP RTP; transport for web audio is
  not defined yet.
