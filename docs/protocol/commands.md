# Commands

Contents: [Client config keys](#client-config-keys), [Class 1: session](#class-1-session), [Class 2: keys](#class-2-keys), [Class 3: config](#class-3-config), [Class 4: device](#class-4-device), [Errors](#errors-on-any-command).
Framing, types, codes, delivery and state rules: [README.md](README.md). Every
request may also get 400, 413, 500, 501 or 505; only the codes specific to a
command are listed.

Commands marked "session" carry, C→S, the two **session args** of the sender's
REGISTER: `clientId` (uuid) and `instance` (text). Without a live session for
both they get 440; from a new address they move the session there (see
[Session lifecycle](README.md#session-lifecycle)). Only PING and BYE list them
in their tables.

Names in the examples: this client Anna (`clientId`
`3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13`), other clients Ben and Cleo, groups
Stage, FOH and Cam. Anna's configured keys: Stage, FOH, Ben.

## Client config keys

Sent in the REGISTER response and in CONF-CHG: the full effective config of
this client, resolved by the server (globals, link profile, client overrides),
plus its key state.

| Key | Type | Meaning |
|---|---|---|
| `known` | bool | 1 = the client id is in the server config; 0 = unknown client |
| `name` | name or empty | this client's name; empty if unknown |
| `audio.sampleRate` | uint | Hz |
| `audio.framesPerChunk` | uint | samples per RTP packet |
| `ping.intervalMs` | uint | PING period, ms |
| `jitter.<field>` | uint or list | every `JitterConfig` field (see [Configuration](../configuration.md#jitterconfig-libsrcjitterjitterbufferhpp)), e.g. `jitter.storeChunks`, `jitter.depthLevelsChunks` |
| `keys` | uint | number of key records; empty list = `keys:0` |
| `groups` | list of name | every group in the config, in config order (targets to join or talk to) |
| `clients` | list of name | every known client except this one, in config order |

The **key state** is `keysRev` (uint, see
[Key revision](README.md#key-revision)), the `keys` count and, for each key n
(1-based, display order: configured keys in config order, then adhoc keys in
the order they were created):

| Key | Type | Meaning |
|---|---|---|
| `keys.<n>.target` | name | the group or client |
| `keys.<n>.type` | enum `group` `client` | kind of the target |
| `keys.<n>.hear` | bool | hear on (JOIN/LEAVE) |
| `keys.<n>.talk` | bool | talk on (TALK/TALK-STOP) |
| `keys.<n>.volume` | percent | how loud this client hears the target (SET-LISTEN-VOLUME) |
| `keys.<n>.adhoc` | bool | 1 = not in the config: created by JOIN or TALK |
| `keys.<n>.autoJoin` | bool | config start value of `hear`; 0 for adhoc keys |
| `keys.<n>.autoTalk` | bool | config start value of `talk`; 0 for adhoc keys |

Every response to a state command and to ADD-KEY/REMOVE-KEY carries the same
key state (see [State commands](README.md#state-commands)).

An unknown client gets `known:0`, an empty `name`, `keys:0`, empty `groups` and
empty `clients`.

The client applies all values, except key fields with a pending slot (pending
state wins). It applies the key state only if `keysRev` is higher than the last
applied one; a REGISTER response always. A change of `audio.*` or `jitter.*`
MAY restart its audio streams.

## Class 1: session

### REGISTER (1-1), C→S, resend

Opens a session for `clientId` and `instance` at the sender's peer address.
Sent first; sent again after 440 or an S→C BYE.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `type` | enum `desktop` `hardware` `web` | yes | client kind |
| `clientId` | uuid | yes | generated on the client's first start and saved in its config; binds the device to a configured client |
| `rtpPort` | uint 1..65535 | no | fixed client UDP port the server sends the mix to, at the peer address IP; without it the server learns address and port from the client's RTP (see [RTP rules](README.md#where-the-server-sends-a-clients-mix)) |
| `ssrc` | uint | yes | random 32-bit RTP SSRC, picked anew for every new REGISTER (not for resends) |
| `link` | enum `ethernet` `wifi` | yes | selects the jitter link profile (a client override may force another) |
| `appVersion` | text | yes | client application version |
| `instance` | text | yes | random value (e.g. 16 hex digits) the client picks once per process start |

Response 0 args: `serverRtpPort` (uint, the server's single UDP RTP port),
`versions` (list of uint, see [Versions](README.md#versions)) plus every
[client config key](#client-config-keys) and the key state. The client resets
its last applied TALKERS and CONF-CHG frame ids. Right after the response the
server sends TALKERS (also when empty).

| Code | When |
|---|---|
| 409 | `ssrc` is held by a session of another client id; no session is created; pick a new SSRC and register again |
| 422 | arg missing or invalid |
| 505 | version not supported; carries `versions`; the client retries every 60 s |

An unknown client id still gets 0 (see the config keys). The server logs it and
records it in the state file.

A REGISTER for the client id of an existing session replaces that session (see
[Session lifecycle](README.md#session-lifecycle)); that session never counts as
"another" for the `ssrc` check. A different `instance` than the stored one
clears the client's stored frame ids and response cache entries and sets its
`keysRev` to 1.

```
RAPTOR:2:1|REGISTER-1-1-6~type:hardware~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
RAPTOR:2:1|REGISTER-1-1-7~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000~ssrc:2864434397~link:ethernet~appVersion:2.0.0~instance:9c4e7a1b5d2f8036
RAPTOR:2:1|0~REGISTER-1-1-51~serverRtpPort:5004~versions:2~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~keysRev:1~keys:3~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~groups:Stage,FOH,Cam~clients:Ben,Cleo
```

Unknown client, and an SSRC conflict:

```
RAPTOR:2:1|0~REGISTER-1-1-27~serverRtpPort:5004~versions:2~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~keysRev:1~keys:0~groups:~clients:
RAPTOR:2:1|409~REGISTER-1-1-1~error:ssrc in use
```

### PING (1-2), C→S, session, once

Keep-alive, every `ping.intervalMs`, forever, also while offline.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `clientId` | uuid | yes | the session's client id |
| `instance` | text | yes | the session's `instance` |

Response 0: no args. 440: register again. From a new address it moves the
session there (NAT port change, roaming) and is answered 0.

```
RAPTOR:2:2|PING-1-2-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:2|0~PING-1-2-0
RAPTOR:2:2|440~PING-1-2-1~error:no session for this client and instance
```

### BYE (1-3), both, session, resend

Ends the session. The receiver answers; the server drops the session when it
gets or sends a BYE (RTP reset). Hear and talk stay in the state file.

- C→S: client shutdown.
- S→C: e.g. server shutdown. The client registers again (resend every 1 s,
  forever).

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `clientId` | uuid | C→S yes | the session's client id |
| `instance` | text | C→S yes | the session's `instance` |
| `reason` | text | no | why, for logs |

Response 0: no args.

```
RAPTOR:2:9|BYE-1-3-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:9|0~BYE-1-3-0
RAPTOR:2:4|BYE-1-3-1~reason:shutdown
RAPTOR:2:4|0~BYE-1-3-0
```

## Class 2: keys

### State commands (2-1 .. 2-5), both, session, state

JOIN, LEAVE, TALK, TALK-STOP and SET-LISTEN-VOLUME set one field of one key of
this client. Delivery, slots and crossing: [State commands](README.md#state-commands).

| Command | Sets | Args | Target not a key |
|---|---|---|---|
| JOIN (2-1) | `hear:1` | `target` | group: new adhoc key hear 1, talk 0; client: 0, no change |
| LEAVE (2-2) | `hear:0` | `target` | group: 0, no change; client: new adhoc key hear 0, talk 0 |
| TALK (2-3) | `talk:1` | `target` | new adhoc key talk 1; hear 0 for a group, 1 for a client |
| TALK-STOP (2-4) | `talk:0` | `target` optional; absent = every key | 0, no change |
| SET-LISTEN-VOLUME (2-5) | `volume` | `target`, `volume` (percent) | 404 |

| Arg | Type | Meaning |
|---|---|---|
| `target` | name | a group or client, see [Names and targets](README.md#names-and-targets) |
| `volume` | percent | SET-LISTEN-VOLUME only |

- A new adhoc key has volume 100. The default of an adhoc key is hear 0,
  talk 0 for a group and hear 1, talk 0 for a client (a client is heard
  directly without a key). An adhoc key that equals its default is removed (its
  volume is lost).
- C→S response, for 0 and for every error code once the session and known
  client checks passed: the client's full key state (`keys` records). Error
  codes add `error`.
- S→C (admin): the server already changed its state. Args: `target` as above
  (absent on TALK-STOP for every key, `volume` on SET-LISTEN-VOLUME) plus the
  client's full key state after the change. The client adopts it for every
  target its own pending slots do not cover. Response 0: no args.

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | `target` is no group or client name; SET-LISTEN-VOLUME on a target that is not a key |
| 422 | `target` is the sender itself; `volume` out of range |

JOIN Cam (not a key: adhoc), an unknown name, an escaped name, LEAVE FOH, then
LEAVE Cleo (not a key: an adhoc key with hear 0 mutes her direct talk). The
examples of this class are one run of one session, `keysRev` counts up from the
REGISTER response (1):

```
RAPTOR:2:3|JOIN-2-1-3~target:Cam~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:3|0~JOIN-2-1-34~keysRev:2~keys:4~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0
RAPTOR:2:4|JOIN-2-1-3~target:Monitors~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:4|404~JOIN-2-1-35~error:unknown target~keysRev:2~keys:4~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0
RAPTOR:2:5|JOIN-2-1-3~target:Stage\c left\pright~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:5|404~JOIN-2-1-35~error:unknown target~keysRev:2~keys:4~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0
RAPTOR:2:6|LEAVE-2-2-3~target:FOH~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:6|0~LEAVE-2-2-34~keysRev:3~keys:4~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0
RAPTOR:2:7|LEAVE-2-2-3~target:Cleo~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:7|0~LEAVE-2-2-42~keysRev:4~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
```

TALK to a group, then directly to Cleo (already an adhoc key), then to itself:

```
RAPTOR:2:8|TALK-2-3-3~target:Stage~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:8|0~TALK-2-3-42~keysRev:5~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:1~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:9|TALK-2-3-3~target:Cleo~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:9|0~TALK-2-3-42~keysRev:6~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:1~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:1~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:10|TALK-2-3-3~target:Anna~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:10|422~TALK-2-3-43~error:target is the sender~keysRev:6~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:1~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:1~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
```

TALK-STOP for one key, then for every key:

```
RAPTOR:2:11|TALK-STOP-2-4-3~target:Stage~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:11|0~TALK-STOP-2-4-42~keysRev:7~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:1~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:12|TALK-STOP-2-4-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:12|0~TALK-STOP-2-4-42~keysRev:8~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
```

SET-LISTEN-VOLUME on a key, and on a name that is no key:

```
RAPTOR:2:13|SET-LISTEN-VOLUME-2-5-4~target:FOH~volume:60~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:13|0~SET-LISTEN-VOLUME-2-5-42~keysRev:9~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:60~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:14|SET-LISTEN-VOLUME-2-5-4~target:Monitors~volume:60~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:14|404~SET-LISTEN-VOLUME-2-5-43~error:unknown target~keysRev:9~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:60~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
```

S→C (admin): TALK Stage, then TALK-STOP for every key:

```
RAPTOR:2:21|TALK-2-3-43~target:Stage~keysRev:10~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:1~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:60~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:21|0~TALK-2-3-0
RAPTOR:2:22|TALK-STOP-2-4-42~keysRev:11~keys:5~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:60~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Cam~keys.4.type:group~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:1~keys.4.autoJoin:0~keys.4.autoTalk:0~keys.5.target:Cleo~keys.5.type:client~keys.5.hear:0~keys.5.talk:0~keys.5.volume:100~keys.5.adhoc:1~keys.5.autoJoin:0~keys.5.autoTalk:0
RAPTOR:2:22|0~TALK-STOP-2-4-0
```

### TALKERS (2-6), S→C, latest

Who this client hears right now by the [Mix rules](README.md#mix-rules): every
client with a session whose talk reaches it; a direct talker only while it is
online. Sent after every REGISTER response and on every change of the list.

| Arg | Type | Meaning |
|---|---|---|
| `talkers` | uint | number of records; `talkers:0` = nobody |
| `talkers.<n>.name` | name | the talking client |
| `talkers.<n>.via` | enum `direct` `group` | `direct` if it talks to this client directly (wins over a group) |
| `talkers.<n>.group` | name | only with `via:group`: the first group in this client's key order it is heard through |

Records are ordered direct first, then by name. Response 0: no args. The client
applies a TALKERS only if its frame id is higher than the last applied one, and
answers 0 either way.

```
RAPTOR:2:30|TALKERS-2-6-6~talkers:2~talkers.1.name:Ben~talkers.1.via:direct~talkers.2.name:Cleo~talkers.2.via:group~talkers.2.group:Stage
RAPTOR:2:30|0~TALKERS-2-6-0
RAPTOR:2:31|TALKERS-2-6-1~talkers:0
```

## Class 3: config

### CONF-CHG (3-1), S→C, latest

Sent to every client with a session after a successful reload (file change,
RELOAD, ADD-KEY, REMOVE-KEY).

Args: every [client config key](#client-config-keys) and the key state (no
`serverRtpPort`, no `versions`). The client replaces its whole config, except
key fields with a pending slot. Response 0: no args, also to one skipped as
old. 422: invalid audio or jitter config; the client keeps its previous config.

```
RAPTOR:2:12|CONF-CHG-3-1-49~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~keysRev:12~keys:3~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Cleo~keys.3.type:client~keys.3.hear:1~keys.3.talk:1~keys.3.volume:100~keys.3.adhoc:1~keys.3.autoJoin:0~keys.3.autoTalk:0~groups:Stage,FOH~clients:Ben,Cleo
RAPTOR:2:12|0~CONF-CHG-3-1-0
```

### RELOAD (3-2), C→S, resend

Reloads the server config file, as a file change does. RELOAD is sessionless:
it needs no session and never moves a peer address. `clientId` and `instance`
are used only to answer 403 when they name a live session of an unknown client;
absent, partial or not naming a live session, the request is handled as
sessionless. Valid config: the server applies
it, drops state of groups and clients no longer in the config, sends CONF-CHG
to every client with a session, then answers 0. Invalid config: the old config
stays, nothing is sent, the error is logged and returned.

Args: `clientId` and `instance`, optional. Response 0: no args.

| Code | When |
|---|---|
| 403 | `clientId` and `instance` name a live session of an unknown client |
| 460 | the config does not load or validate (also: the worst-case key state or TALKERS frame of some client would exceed 8192 bytes, see [Limits](README.md#limits)); `error` is `<file>:<line>: <message>` |

```
RAPTOR:2:18|RELOAD-3-2-0
RAPTOR:2:18|0~RELOAD-3-2-0
RAPTOR:2:18|460~RELOAD-3-2-1~error:server.hcl\c12\c unknown block "grp"
```

### ADD-KEY (3-3), C→S, session, resend

Adds a configured key to this client: the server adds a `key "<target>"` block
to the client's block in server.hcl (comments kept, atomic write), then reloads
as RELOAD does (CONF-CHG to every client with a session, this one included).

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `target` | name | yes | group or client |
| `position` | uint | no | 1-based place among the configured keys, 1..count+1; absent = last |

The new key has no `autoJoin`/`autoTalk` in the file (config defaults). If the
target was an adhoc key, its hear, talk and volume are kept and it is no longer
adhoc; otherwise hear and talk start from the config defaults, volume 100.

Response 0 and every error code after the session checks: the client's full key
state.

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | `target` is no group or client name |
| 409 | `target` is already a configured key |
| 422 | `target` is the sender; `position` out of range |
| 460 | the edited config does not validate; the file is not changed |
| 500 | writing the file failed; nothing changed |

```
RAPTOR:2:15|ADD-KEY-3-3-4~target:Cam~position:2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:15|0~ADD-KEY-3-3-34~keysRev:13~keys:4~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:Cam~keys.2.type:group~keys.2.hear:0~keys.2.talk:0~keys.2.volume:100~keys.2.adhoc:0~keys.2.autoJoin:0~keys.2.autoTalk:0~keys.3.target:FOH~keys.3.type:group~keys.3.hear:1~keys.3.talk:0~keys.3.volume:80~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0~keys.4.target:Ben~keys.4.type:client~keys.4.hear:1~keys.4.talk:0~keys.4.volume:100~keys.4.adhoc:0~keys.4.autoJoin:1~keys.4.autoTalk:0
RAPTOR:2:16|ADD-KEY-3-3-3~target:Ben~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:16|409~ADD-KEY-3-3-27~error:already a key~keysRev:13~keys:3~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0
```

### REMOVE-KEY (3-4), C→S, session, resend

Removes a configured key: the server deletes the `key` block from server.hcl
and reloads as ADD-KEY does. If its state differs from the adhoc default of
its kind (see [State commands](#state-commands-2-1--2-5-both-session-state)),
it stays as an adhoc key with its state; otherwise its state is dropped.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `target` | name | yes | a configured key of this client |

Response 0 and every error code after the session checks: the client's full key
state.

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | `target` is not a configured key of this client (adhoc keys go away with LEAVE and TALK-STOP) |
| 460 | the edited config does not validate; the file is not changed |
| 500 | writing the file failed; nothing changed |

FOH had hear on, so it stays as an adhoc key at the end; then a failed write:

```
RAPTOR:2:17|REMOVE-KEY-3-4-3~target:FOH~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:17|0~REMOVE-KEY-3-4-26~keysRev:14~keys:3~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:Ben~keys.2.type:client~keys.2.hear:1~keys.2.talk:0~keys.2.volume:100~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:FOH~keys.3.type:group~keys.3.hear:1~keys.3.talk:0~keys.3.volume:80~keys.3.adhoc:1~keys.3.autoJoin:0~keys.3.autoTalk:0
RAPTOR:2:17|500~REMOVE-KEY-3-4-27~error:server.hcl\c write failed~keysRev:14~keys:3~keys.1.target:Stage~keys.1.type:group~keys.1.hear:1~keys.1.talk:0~keys.1.volume:100~keys.1.adhoc:0~keys.1.autoJoin:1~keys.1.autoTalk:0~keys.2.target:FOH~keys.2.type:group~keys.2.hear:1~keys.2.talk:0~keys.2.volume:80~keys.2.adhoc:0~keys.2.autoJoin:1~keys.2.autoTalk:0~keys.3.target:Ben~keys.3.type:client~keys.3.hear:1~keys.3.talk:0~keys.3.volume:100~keys.3.adhoc:0~keys.3.autoJoin:1~keys.3.autoTalk:0
```

## Class 4: device

### SET-VOLUME (4-1), S→C, resend

The client sets its output volume and saves it to its config file.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `volume` | percent | yes | output volume |

Response 0: no args. 422: out of range. 500: saving failed; the value is applied in memory.

```
RAPTOR:2:5|SET-VOLUME-4-1-1~volume:80
RAPTOR:2:5|0~SET-VOLUME-4-1-0
```

### SET-GAIN (4-2), S→C, resend

The client sets its microphone gain and saves it to its config file.

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `gain` | percent | yes | microphone gain |

Response 0: no args. 422: out of range. 500: saving failed; the value is applied in memory.

```
RAPTOR:2:6|SET-GAIN-4-2-1~gain:120
RAPTOR:2:6|0~SET-GAIN-4-2-0
```

### ALARM (4-3), C→S→C, session, resend

Information for one client: the server forwards it to the target, which signals
it on its own hardware (a tone on a desktop client, a buzzer on dedicated
hardware). There is no group alarm. `duration:0` stops a playing alarm.

C→S:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `target` | name | yes | a client; may be the sender itself |
| `duration` | uint 0..60 | yes | seconds |

The server sends ALARM S→C to the target if it has a session, then answers 0
without waiting for the target's response.

| Code | When |
|---|---|
| 403 | the sender is an unknown client |
| 404 | `target` is no group or client name |
| 422 | `target` is a group; `duration` out of range |
| 480 | the target has no session |

S→C:

| Arg | Type | Required | Meaning |
|---|---|---|---|
| `from` | name | yes | the client that raised the alarm |
| `duration` | uint 0..60 | yes | seconds; a new alarm replaces a playing one |

Response 0: no args.

```
RAPTOR:2:19|ALARM-4-3-4~target:Ben~duration:5~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:19|0~ALARM-4-3-0
RAPTOR:2:7|ALARM-4-3-2~from:Anna~duration:5
RAPTOR:2:7|0~ALARM-4-3-0
RAPTOR:2:20|ALARM-4-3-4~target:Stage~duration:5~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:20|422~ALARM-4-3-1~error:target is a group
RAPTOR:2:21|ALARM-4-3-4~target:Cleo~duration:10~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:21|480~ALARM-4-3-1~error:target not connected
```

## Errors on any command

The requests below are wrong on purpose: argc does not match, name does not
match a known class and id, unknown class/id, unparsable name, unsupported
version (a v1 frame). A class/id pair that is not a command is 501, even with a
known class; 400 is only for a known pair with a wrong name or argc.

```
RAPTOR:2:30|JOIN-2-1-4~target:Stage~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:30|400~JOIN-2-1-1~error:argc 4 but 3 args
RAPTOR:2:31|LEAVE-2-1-3~target:Stage~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~instance:9c4e7a1b5d2f8036
RAPTOR:2:31|400~LEAVE-2-1-1~error:name does not match class and id
RAPTOR:2:32|JOIN-2-9-0
RAPTOR:2:32|501~JOIN-2-9-1~error:unknown command
RAPTOR:2:33|TALKERS-2-6-1~talkers:0
RAPTOR:2:33|501~TALKERS-2-6-1~error:not accepted in this direction
RAPTOR:2:34|join
RAPTOR:2:34|400~ERROR-0-0-1~error:bad name
RAPTOR:1:35|MUTE-2-5-1~group:stage
RAPTOR:2:35|505~MUTE-2-5-2~error:version 2 only~versions:2
```
