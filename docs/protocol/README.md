# RAPTOR control protocol, version 1

The control channel between interkom clients and the server: registration,
keep-alive, mute/deaf, config, talk and attention. Audio itself travels as RTP
over UDP and is not part of this protocol.

- [commands.md](commands.md): every command with its arguments, codes and examples.
- [sequences.md](sequences.md): sequence diagrams of the main flows.

Words: **side** = client or server. **Request** = a frame that asks the other
side to do something. **Response** = the answer to exactly one request.
"MUST", "MUST NOT" and "MAY" are used as in RFC 2119.

## Transport

- One TCP port on the server. Desktop and hardware clients use raw TCP.
- Later a WebSocket on the same port, for web clients. The server tells the two
  apart by the first bytes of a new connection:
  - `GET ` starts an HTTP/1.1 request: the server performs the WebSocket
    upgrade (RFC 6455) on request target `/raptor`; any other target gets HTTP
    `404` and the connection is closed.
  - `RAPTOR:` starts a raw connection: the bytes are already the first frame.
  - The server compares bytes as they arrive; as soon as they cannot be the
    start of either prefix, it closes the connection.
- Raw TCP: frames are lines, each ending with one LF (`\n`, 0x0A).
- WebSocket: each text message carries exactly one frame, without the trailing
  LF; a receiver strips one trailing LF if present. Binary messages close the
  connection (status 1003).
- Everything is UTF-8. Invalid UTF-8 is a bad frame (400).

## Frame

```
RAPTOR:<version>:<frame-id>|<NAME>-<class>-<id>-<argc>~key:value~key:value
RAPTOR:<version>:<frame-id>|<code>~<NAME>-<class>-<id>-<argc>~key:value
```

The first line is a request, the second a response. After `|`, a request starts
with a letter (the command name), a response with a digit (the code).

```
RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000~ssrc:2864434397~link:wifi~appVersion:2.0.0
RAPTOR:1:1|0~PING-1-2-0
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
6. The command is identified by class and id; the command name MUST match the
   one in [Classes and ids](#classes-and-ids).
7. Args may come in any order. Receivers MUST ignore keys they do not know.

Any violation is a bad frame (400). Because separators inside values are always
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

- Each side numbers the requests it sends: 1, 2, 3, ... per connection, wrapping
  from 4294967295 back to 1. The two counters are independent.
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
- If the request name could not be parsed, the response name is `ERROR-0-0`.
- A request without a response for 5 s means the connection is broken (see
  [Lifecycle](#connection-lifecycle)).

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
| 400 | Bad frame | grammar, escaping, argc, duplicate key, invalid UTF-8, name not matching class/id |
| 404 | Not found | unknown group or client id, or the client is not a member of the group |
| 409 | Conflict | REGISTER: the SSRC is used by another session |
| 413 | Frame too long | line over 65536 bytes |
| 422 | Invalid argument | required arg missing, wrong type, out of range, wrong combination |
| 440 | No session | this connection has no registered session |
| 460 | Config invalid | RELOAD: the config file does not load; the old config stays |
| 480 | Target offline | ALARM: no target client is connected |
| 500 | Internal error | unexpected failure on the receiver |
| 501 | Unknown command | class/id not known, or not accepted in this direction |
| 505 | Version not supported | prefix version is not 1; the receiver closes the connection after the response |

## Classes and ids

C = client, S = server. "Session" = the sender must be registered on this
connection, otherwise 440.

| Class | Id | Command | Direction | Session | Retried |
|---|---|---|---|---|---|
| 0 | 0 | ERROR | response name only | | |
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
2. Sends REGISTER first. Its response carries the server RTP port and the full
   effective config.
3. Sends PING every `ping.intervalMs` (1000), forever.
4. The connection is broken when TCP fails, when a request gets no response for
   5 s, when a response is 440, or when the server sends BYE. Then the client
   closes the connection and goes back to step 1.
5. After a new REGISTER it keeps its pending retried commands (see
   [Retried commands](#retried-commands)).
6. On shutdown it sends BYE and closes after the response (or after 5 s).

Server:

- REGISTER creates a session in memory: client id, SSRC, client RTP address
  (TCP peer IP + `rtpPort`), connection, last PING time, SEND-TO state. Nothing
  of it is written to the DB except an unknown client id.
- A REGISTER with a client id that already has a session replaces it: the old
  SSRC is forgotten (RTP reset), its SEND-TO is dropped, its pending retried
  commands are dropped, and its old connection, if another one, is closed.
- 5 minutes without PING: the server drops the session (RTP reset) and closes
  its connection.
- BYE from the client: the server drops the session at once.
- RTP packets with an SSRC that no session holds are dropped.

## RTP rules

- One server UDP port for all clients, sent in the REGISTER response. The
  server tells clients apart by SSRC.
- A client sends RTP only while it is unmuted in at least one of its groups or
  has an active SEND-TO.
- The server sends no RTP to a client that is deaf in all its groups or has
  nothing to hear. The client treats the missing packets as silence, not loss.

## Retried commands

MUTE, UNMUTE, DEAF, UNDEAF, SEND-TO and SEND-STOP set a state. Their sender
repeats the request every 1 s, each time with a new frame id, until a response
to any of the attempts arrives.

- 0 confirms the state. A non-zero code ends the retries as failed.
- One pending slot per state and group: mute (MUTE/UNMUTE), deaf (DEAF/UNDEAF)
  and send (SEND-TO/SEND-STOP). A newer command replaces the pending one in its
  slot; only responses to attempts of the newest command count. A command
  without `group` (all groups) also clears the per-group slots of its state.
- Client: pending slots survive a reconnect. After the new REGISTER response
  the client drops slots for groups that are no longer in `groups`, then
  resends the rest.
- Server: pending slots die with the session; the REGISTER response carries
  the server's state anyway.

The requests are idempotent: receiving one twice is harmless.

## Open questions

- Web client audio: browsers cannot send raw UDP RTP; transport for web audio is
  not defined yet (`rtpPort` is required in REGISTER).
- Does deaf in all groups also block a SEND-TO aimed at that client directly?
  Proposed: no, a direct SEND-TO is always heard.
