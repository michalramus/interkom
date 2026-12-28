# Commands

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
| `jitter.<field>` | uint or list | every `JitterConfig` field (see the main README), e.g. `jitter.storeChunks`, `jitter.depthLevelsChunks` |
| `groups` | list of gid | groups this client is a member of, in display order; empty if unknown |
| `groups.<gid>.name` | text | display name of the group |
| `groups.<gid>.mute` | bool | this client is muted in the group |
| `groups.<gid>.deaf` | bool | this client is deaf in the group |
| `groups.<gid>.volume` | percent | how loud this client hears the group |
| `clients` | list of uuid | other known clients (targets for SEND-TO and ALARM), without this client |
| `clients.<uuid>.name` | text | display name of that client |

The client applies all values. A change of `audio.*` or `jitter.*` MAY restart
its audio streams.

## Class 1: session

### REGISTER (1-1), C→S

Opens a session on this connection. Sent first on every connection; may be sent
again to re-register.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `type` | enum `desktop` `hardware` `web` | yes | client kind |
| `clientId` | uuid | yes | generated on the client's first start and saved in its config |
| `rtpPort` | uint 1..65535 | yes | client UDP port the server sends RTP to (at the TCP peer IP) |
| `ssrc` | uint | yes | random 32-bit RTP SSRC, picked anew for every REGISTER |
| `link` | enum `ethernet` `wifi` | yes | selects the jitter link profile (a client override may force another) |
| `appVersion` | text | yes | client application version |

Response 0 args: `rtpPort` (uint, the server's single UDP RTP port) plus every
[client config key](#client-config-keys).

| Code | When |
|---|---|
| 409 | `ssrc` is held by another session; pick a new SSRC and register again |
| 422 | arg missing or invalid |

An unknown client id still gets 0: `known:0`, empty `name`, empty `groups`. The
server logs it and records it in the DB.

```
RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000~ssrc:2864434397~link:wifi~appVersion:2.0.0
RAPTOR:1:1|0~REGISTER-1-1-34~rtpPort:5004~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage,foh~groups.stage.name:Stage\c left\pright~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~groups.foh.name:FOH~groups.foh.mute:1~groups.foh.deaf:0~groups.foh.volume:80~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01,7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben~clients.7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f.name:Cleo
```

Unknown client, and an SSRC conflict:

```
RAPTOR:1:1|0~REGISTER-1-1-25~rtpPort:5004~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben
RAPTOR:1:1|409~REGISTER-1-1-1~error:ssrc in use
```

### PING (1-2), C→S, session

Keep-alive, every `ping.intervalMs`, forever.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `clientId` | uuid | yes | MUST be the id of this connection's session, otherwise 440 |

Response 0: no args. 440: reconnect and register.

```
RAPTOR:1:2|PING-1-2-1~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13
RAPTOR:1:2|0~PING-1-2-0
RAPTOR:1:2|440~PING-1-2-1~error:no session
```

### BYE (1-3), both, session

Ends the session. The receiver answers, then the sender closes the connection.

- C→S: the server drops the session at once (RTP reset).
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

Response 0: no args. 422: out of range.

```
RAPTOR:1:5|SET-VOLUME-2-1-1~volume:80
RAPTOR:1:5|0~SET-VOLUME-2-1-0
```

### SET-GAIN (2-2), S→C

The client sets its microphone gain and saves it to its config file.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `gain` | percent | yes | microphone gain |

Response 0: no args. 422: out of range.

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

Response 0: no args. 404: unknown group, or the client is not a member.

```
RAPTOR:1:3|MUTE-2-5-1~group:stage
RAPTOR:1:3|0~MUTE-2-5-0
RAPTOR:1:4|UNMUTE-2-6-0
RAPTOR:1:4|0~UNMUTE-2-6-0
RAPTOR:1:7|DEAF-2-7-1~group:foh
RAPTOR:1:7|0~DEAF-2-7-0
RAPTOR:1:8|UNDEAF-2-8-1~group:monitors
RAPTOR:1:8|404~UNDEAF-2-8-1~error:unknown group
```

## Class 3: config

### CONF-CHG (3-1), S→C

Sent to every registered client after a successful reload. Not retried: a client
that loses the connection gets the config in its next REGISTER response.

Args: every [client config key](#client-config-keys) (no `rtpPort`). The client
replaces its whole config, including its mute/deaf state. Response 0: no args.

```
RAPTOR:1:12|CONF-CHG-3-1-28~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage~groups.stage.name:Stage~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben
RAPTOR:1:12|0~CONF-CHG-3-1-0
```

### RELOAD (3-2), C→S

Reloads the server config file, as a file change does. Accepted without a
session (for admin tools). Valid config: the server applies it, cleans clients
removed from the config out of the DB, sends CONF-CHG to every registered
client, then answers 0. Invalid config: the old config stays, nothing is sent,
the error is logged and returned.

No args. Response 0: no args.

| Code | When |
|---|---|
| 460 | the config does not load or validate; `error` is `<file>:<line>: <message>` |

```
RAPTOR:1:6|RELOAD-3-2-0
RAPTOR:1:6|0~RELOAD-3-2-0
RAPTOR:1:6|460~RELOAD-3-2-1~error:server.hcl\c12\c unknown block "grp"
```

## Class 4: talk and attention

Target args, used by SEND-TO and ALARM: exactly one of `client` and `group`,
otherwise 422.

| Arg | Type | Meaning |
|---|---|---|
| `client` | uuid | one client |
| `group` | gid | every member of the group |

### SEND-TO (4-1), C→S, session, retried

Starts talking to a target. At most one SEND-TO per client is active; a new one
replaces it. Re-registration drops it; the client sends it again if its user
still holds it.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `client` or `group` | | yes | the target |
| `exclusive` | bool | yes | 1 = only the target hears me; 0 = the target and my groups (by my mute state) |

Response 0: no args. 404: unknown client or group. The target does not need to
be online.

```
RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1
RAPTOR:1:10|0~SEND-TO-4-1-0
RAPTOR:1:11|SEND-TO-4-1-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~exclusive:0
RAPTOR:1:11|0~SEND-TO-4-1-0
RAPTOR:1:13|SEND-TO-4-1-3~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~group:foh~exclusive:0
RAPTOR:1:13|422~SEND-TO-4-1-1~error:client and group both given
```

### SEND-STOP (4-2), C→S, session, retried

Stops the active SEND-TO. Answers 0 also when none is active.

No args. Response 0: no args.

```
RAPTOR:1:14|SEND-STOP-4-2-0
RAPTOR:1:14|0~SEND-STOP-4-2-0
```

### ALARM (4-3), C→S→C, session

Makes the target play an attention sound for a time. `duration:0` stops a
playing alarm. Not retried.

C→S:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `client` or `group` | | yes | the target |
| `duration` | uint 0..60 | yes | seconds |

The server sends ALARM S→C to every connected target client (not to the
sender), then answers 0 without waiting for their responses.

| Code | When |
|---|---|
| 404 | unknown client or group |
| 480 | no target client is connected |

S→C:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `from` | uuid | yes | the client that raised the alarm |
| `group` | gid | no | present when the alarm was sent to a group |
| `duration` | uint 0..60 | yes | seconds; a new alarm replaces a playing one |

Response 0: no args.

```
RAPTOR:1:15|ALARM-4-3-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~duration:5
RAPTOR:1:15|0~ALARM-4-3-0
RAPTOR:1:7|ALARM-4-3-2~from:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~duration:5
RAPTOR:1:7|0~ALARM-4-3-0
RAPTOR:1:16|ALARM-4-3-2~group:foh~duration:10
RAPTOR:1:16|480~ALARM-4-3-1~error:no target connected
```

## Errors on any command

The requests below are wrong on purpose: argc does not match, name does not
match class and id, unknown command, unparsable name, unsupported version.

```
RAPTOR:1:17|MUTE-2-5-2~group:stage
RAPTOR:1:17|400~MUTE-2-5-1~error:argc 2 but 1 args
RAPTOR:1:18|MUTE-2-9-0
RAPTOR:1:18|400~MUTE-2-9-1~error:name does not match class and id
RAPTOR:1:19|FOO-7-1-0
RAPTOR:1:19|501~FOO-7-1-1~error:unknown command
RAPTOR:1:20|mute
RAPTOR:1:20|400~ERROR-0-0-1~error:bad name
RAPTOR:2:21|PING-1-2-0
RAPTOR:1:21|505~PING-1-2-1~error:version 1 only
```
