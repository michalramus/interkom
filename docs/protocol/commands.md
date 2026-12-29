# Commands

Contents: [Client config keys](#client-config-keys), [Class 1: session](#class-1-session), [Class 2: audio state](#class-2-audio-state), [Class 3: config](#class-3-config), [Class 4: talk and attention](#class-4-talk-and-attention), [Errors](#errors-on-any-command).
Framing, types, codes and retries: [README.md](README.md). Every request may
also get 400, 413, 500, 501 or 505; only the codes specific to a command are
listed. Commands marked "session" get 440 without a registered session.

Ids in the examples: this client `3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13`
(Anna), other clients `a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01` (Ben) and
`7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f` (Cleo); groups `stage` and `foh`.

## Client config keys

Sent in the REGISTER response and in CONF-CHG: the full effective config of
this client, resolved by the server (globals, link profile, client overrides).

| Key | Type | Meaning |
|---|---|---|
| `known` | bool | 1 = the client id is in the server config; 0 = unknown client |
| `name` | text | display name of this client; empty if unknown |
| `audio.sampleRate` | uint | Hz |
| `audio.framesPerChunk` | uint | samples per RTP packet |
| `ping.intervalMs` | uint | PING period, ms |
| `jitter.<field>` | uint or list | every `JitterConfig` field (see [Configuration](../configuration.md#jitterconfig-libsrcjitterjitterbufferhpp)), e.g. `jitter.storeChunks`, `jitter.depthLevelsChunks` |
| `groups` | list of gid | groups this client is a member of, in display order; empty if unknown |
| `groups.<gid>.name` | text | display name of the group |
| `groups.<gid>.mute` | bool | this client is muted in the group |
| `groups.<gid>.deaf` | bool | this client is deaf in the group |
| `groups.<gid>.volume` | percent | how loud this client hears the group |
| `clients` | list of uuid | other known clients (targets for SEND-TO and ALARM), without this client; empty if unknown |
| `clients.<uuid>.name` | text | display name of that client |

An unknown client (id not in the server config) gets `known:0`, an empty `name`,
empty `groups` and empty `clients`.

The client applies all values, except mute/deaf values of groups with a pending
slot (see [Retried commands](README.md#retried-commands)). A change of `audio.*` or `jitter.*` MAY restart
its audio streams.

## Class 1: session

### REGISTER (1-1), C→S

Opens a session on this connection. Sent first on every connection; may be sent
again to re-register.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `type` | enum `desktop` `hardware` `web` | yes | client kind |
| `clientId` | uuid | yes | generated on the client's first start and saved in its config |
| `rtpPort` | uint 1..65535 | no | fixed client UDP port the server sends the mix to, at the TCP peer IP; without it the server learns address and port from the client's RTP (see [RTP rules](README.md#where-the-server-sends-a-clients-mix)) |
| `ssrc` | uint | yes | random 32-bit RTP SSRC, picked anew for every REGISTER |
| `link` | enum `ethernet` `wifi` | yes | selects the jitter link profile (a client override may force another) |
| `appVersion` | text | yes | client application version |
| `instance` | text | yes | random value (e.g. 16 hex digits) the client picks once per process start and keeps over reconnects |

Response 0 args: `serverRtpPort` (uint, the server's single UDP RTP port),
`versions` (list of uint, see [Versions](README.md#versions)) plus every
[client config key](#client-config-keys). The prefix version is the server's
highest supported one; the client MUST accept it.

| Code | When |
|---|---|
| 409 | `ssrc` is held by a session of another client id; no session is created; pick a new SSRC and register again |
| 505 | version not supported; carries `versions`; the client retries every 60 s |
| 422 | arg missing or invalid |

An unknown client id still gets 0 (see the config keys). The server logs it and
records it in the DB. An unknown client has no groups: its mute/deaf commands
are answered 0 without effect on the mixes, and SEND-TO, ALARM and RELOAD from
it get 403.

A REGISTER with the client id of an existing session replaces that session and
closes its old connection. That session never counts as "another session" for
the `ssrc` check, so the same client id may register again with the same SSRC.

The server keeps the `instance` per client id in memory. A REGISTER with a
different `instance` than the stored one (client restarted) clears the client's
stored mute/deaf frame ids (see [Frame ids](README.md#frame-ids)).

A client sends `rtpPort` only with client.hcl `fixedRtpPort = true`. Without
it the server sends that client nothing until the client's first RTP packet
(audio or [keepalive](README.md#keepalive)) arrives.

Learned port (default), then the same client with a fixed port:

```
RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
RAPTOR:1:1|REGISTER-1-1-7~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
```

Both get the same answer:

```
RAPTOR:1:1|0~REGISTER-1-1-35~serverRtpPort:5004~versions:1~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage,foh~groups.stage.name:Stage\c left\pright~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~groups.foh.name:FOH~groups.foh.mute:1~groups.foh.deaf:0~groups.foh.volume:80~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01,7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben~clients.7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f.name:Cleo
```

Unknown client, and an SSRC conflict:

```
RAPTOR:1:1|0~REGISTER-1-1-25~serverRtpPort:5004~versions:1~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:~clients:
RAPTOR:1:1|409~REGISTER-1-1-1~error:ssrc in use
```

### PING (1-2), C→S, session

Keep-alive, every `ping.intervalMs`, forever.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `clientId` | uuid | yes | MUST be the id of this connection's session, otherwise 440 |

Response 0: no args. 440: reconnect and register.

A connection that sends PING without a session of its own (it never registered,
or its session ended) gets 440; a `clientId` that is not its session's gets 440
too.

```
RAPTOR:1:2|PING-1-2-1~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13
RAPTOR:1:2|0~PING-1-2-0
RAPTOR:1:2|440~PING-1-2-1~error:no session for this connection
```

### BYE (1-3), both, session

Ends the session. The receiver answers, then the sender closes the connection.

- C→S: the server drops the session at once (RTP reset). Without BYE the
  session outlives the TCP connection (see
  [Connection lifecycle](README.md#connection-lifecycle)).
- S→C: e.g. server shutdown. The client reconnects every 1 s as usual.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `clientId` | uuid | yes | the session's client id |
| `reason` | text | no | why, for logs |

Response 0: no args.

```
RAPTOR:1:9|BYE-1-3-1~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13
RAPTOR:1:9|0~BYE-1-3-0
RAPTOR:1:4|BYE-1-3-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~reason:shutdown
RAPTOR:1:4|0~BYE-1-3-0
```

## Class 2: audio state

### SET-VOLUME (2-1), S→C

The client sets its output volume and saves it to its config file.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `volume` | percent | yes | output volume |

Response 0: no args. 422: out of range. 500: saving failed; the value is applied in memory.

```
RAPTOR:1:5|SET-VOLUME-2-1-1~volume:80
RAPTOR:1:5|0~SET-VOLUME-2-1-0
```

### SET-GAIN (2-2), S→C

The client sets its microphone gain and saves it to its config file.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `gain` | percent | yes | microphone gain |

Response 0: no args. 422: out of range. 500: saving failed; the value is applied in memory.

```
RAPTOR:1:6|SET-GAIN-2-2-1~gain:120
RAPTOR:1:6|0~SET-GAIN-2-2-0
```

### MUTE (2-5), UNMUTE (2-6), DEAF (2-7), UNDEAF (2-8), both, session, retried

Set this client's mute or deaf state, per group or in all its groups.

- C→S: the server stores the state in the DB and updates the mix.
- S→C: the server changed the state (later: admin panel); the client updates
  its state and UI.
- Muted: the client's audio is not mixed into that group. Deaf: the client
  hears nothing from that group. See [RTP rules](README.md#rtp-rules).

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `group` | gid | no | the group; absent = all groups of the client |

C→S response, for 0 and for every error code once a session exists: the
server's resulting state of this kind (`mute` for MUTE/UNMUTE, `deaf` for
DEAF/UNDEAF) for all the client's groups, as in REGISTER: `groups` plus
`groups.<gid>.mute` or `groups.<gid>.deaf`. Error codes add `error`. The client
adopts it (see
[Client and server commands that cross](README.md#client-and-server-commands-that-cross)).
S→C response 0: no args.

404: group not in the config, or the client is not a member. An unknown client
gets 0 with an empty `groups` and no effect on the mixes.

The server applies a C→S command unless its frame id is lower than the stored
highest one of a group it covers (see
[Frame ids](README.md#frame-ids)); it answers either way, and drops its own
pending S→C slot that overlaps the groups it applied. A client that gets an S→C command applies it for the
groups its own pending slot does not cover and answers 0.

```
RAPTOR:1:3|MUTE-2-5-1~group:stage
RAPTOR:1:3|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1
RAPTOR:1:4|UNMUTE-2-6-0
RAPTOR:1:4|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:0
RAPTOR:1:7|DEAF-2-7-1~group:foh
RAPTOR:1:7|0~DEAF-2-7-3~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:1
RAPTOR:1:8|UNDEAF-2-8-1~group:monitors
RAPTOR:1:8|404~UNDEAF-2-8-4~error:unknown group~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:1
```

## Class 3: config

### CONF-CHG (3-1), S→C

Sent to every registered client after a successful reload. Not retried: a client
that loses the connection gets the config in its next REGISTER response.

Args: every [client config key](#client-config-keys) (no `serverRtpPort`, no
`versions`). The client replaces its whole config, including its mute/deaf
state, except groups with a pending slot (pending state wins). Response 0: no
args. 422: invalid audio or jitter config; the client keeps its previous config.

```
RAPTOR:1:12|CONF-CHG-3-1-28~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage~groups.stage.name:Stage~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben
RAPTOR:1:12|0~CONF-CHG-3-1-0
```

### RELOAD (3-2), C→S

Reloads the server config file, as a file change does. Accepted without a
session (for admin tools); a connection whose session belongs to an unknown
client gets 403. Valid config: the server applies it, cleans clients
removed from the config out of the DB, sends CONF-CHG to every registered
client, then answers 0. Invalid config: the old config stays, nothing is sent,
the error is logged and returned.

No args. Response 0: no args.

| Code | When |
|---|---|
| 403 | the session's client is unknown |
| 460 | the config does not load or validate; `error` is `<file>:<line>: <message>` |

```
RAPTOR:1:6|RELOAD-3-2-0
RAPTOR:1:6|0~RELOAD-3-2-0
RAPTOR:1:6|460~RELOAD-3-2-1~error:server.hcl\c12\c unknown block "grp"
```

## Class 4: talk and attention

Target args, used by SEND-TO: exactly one of `client` and `group`,
otherwise 422.

| Arg | Type | Meaning |
|---|---|---|
| `client` | uuid | one client |
| `group` | gid | every member of the group |

### SEND-TO (4-1), C→S, session, retried

Starts talking to a target. At most one SEND-TO per client is active; a new one
replaces it. Re-registration drops it (the server forgets the talk state with
the session); the client sends it again if its user still holds it.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `client` or `group` | | yes | the target |
| `exclusive` | bool | yes | 1 = only the target hears me; 0 = the target and my groups (by my mute state) |

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | client or group not in the config; the client clears its talk state and shows it |

Response 0: no args. The target does not need to be online.

Deaf: a SEND-TO aimed directly at a client is heard even if that client is
deaf. A SEND-TO aimed at a group is not heard by members deaf in that group.

```
RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1
RAPTOR:1:10|0~SEND-TO-4-1-0
RAPTOR:1:11|SEND-TO-4-1-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~exclusive:0
RAPTOR:1:11|0~SEND-TO-4-1-0
RAPTOR:1:13|SEND-TO-4-1-3~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~group:foh~exclusive:0
RAPTOR:1:13|422~SEND-TO-4-1-1~error:client and group both given
```

### SEND-STOP (4-2), C→S, session, retried

Stops the active SEND-TO. Answers 0 also when none is active, and also to an
unknown client.

No args. Response 0: no args.

```
RAPTOR:1:14|SEND-STOP-4-2-0
RAPTOR:1:14|0~SEND-STOP-4-2-0
```

### ALARM (4-3), C→S→C, session

Information for one client: the server forwards it to the target, which
signals it on its own hardware (a tone on a desktop client, a buzzer on
dedicated hardware). There is no group alarm. `duration:0` stops a playing
alarm; it is a normal ALARM. Not retried.

C→S:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `client` | uuid | yes | the target; may be the sender itself |
| `duration` | uint 0..60 | yes | seconds |

The server sends ALARM S→C to the target if it is connected, then answers 0
without waiting for the target's response.

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | client not in the config |
| 480 | the target is not connected: offline or never connected |

S→C:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `from` | uuid | yes | the client that raised the alarm |
| `duration` | uint 0..60 | yes | seconds; a new alarm replaces a playing one |

Response 0: no args.

```
RAPTOR:1:15|ALARM-4-3-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~duration:5
RAPTOR:1:15|0~ALARM-4-3-0
RAPTOR:1:7|ALARM-4-3-2~from:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~duration:5
RAPTOR:1:7|0~ALARM-4-3-0
RAPTOR:1:16|ALARM-4-3-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~duration:10
RAPTOR:1:16|480~ALARM-4-3-1~error:target not connected
```

## Errors on any command

The requests below are wrong on purpose: argc does not match, name does not
match a known class and id, unknown class/id, unparsable name, unsupported
version. A class/id pair that is not a command is 501, even with a known class;
400 is only for a known pair with a wrong name or argc.

```
RAPTOR:1:17|MUTE-2-5-2~group:stage
RAPTOR:1:17|400~MUTE-2-5-1~error:argc 2 but 1 args
RAPTOR:1:18|UNMUTE-2-5-0
RAPTOR:1:18|400~UNMUTE-2-5-1~error:name does not match class and id
RAPTOR:1:19|MUTE-2-9-0
RAPTOR:1:19|501~MUTE-2-9-1~error:unknown command
RAPTOR:1:22|FOO-7-1-0
RAPTOR:1:22|501~FOO-7-1-1~error:unknown command
RAPTOR:1:20|mute
RAPTOR:1:20|400~ERROR-0-0-1~error:bad name
RAPTOR:2:21|PING-1-2-0
RAPTOR:1:21|505~PING-1-2-2~error:version 1 only~versions:1
```
