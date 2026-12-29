# Sequences

Arrow labels are short forms, not frames: `REGISTER [1]` is a REGISTER request
with frame id 1, `0 [1]` its response with code 0. `--x` is a lost datagram.
Full frames: [commands.md](commands.md). Clients: Anna, Ben, Cleo; groups
Stage, FOH, Cam.

Contents: [Registration](#registration), [Out of range and back](#out-of-range-and-back),
[Duplicate request](#duplicate-request-answered-from-the-cache), [JOIN an adhoc group](#join-an-adhoc-group),
[TALK to a group and directly](#talk-to-a-group-and-directly), [ADD-KEY](#add-key-and-conf-chg),
[Server restart](#server-restart), [Crossing admin LEAVE and client JOIN](#crossing-admin-leave-and-client-join),
[RTP port change](#rtp-port-change), [ALARM](#alarm), [WebSocket](#websocket).

## Registration

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    C->>S: UDP REGISTER [1] type, clientId, ssrc, link, appVersion, instance (rtpPort only if fixed)
    alt ssrc used by a session of another client id
        S-->>C: 409 [1]
        C->>S: REGISTER [2] new ssrc
    end
    Note over S: session keyed by clientId and instance, peer address = source of the datagram
    S-->>C: 0 [n] serverRtpPort, versions, config, keys, groups, clients
    S->>C: TALKERS [1] current list (may be empty)
    C-->>S: 0 [1]
    C->>S: RTP keepalive (no payload) from client RTP port P
    Note over S: source IP = peer address IP: mix goes to that IP and P
    loop every 5 s while no key has talk on
        C->>S: RTP keepalive
    end
    loop every ping.intervalMs
        C->>S: PING [n] clientId, instance
        S-->>C: 0 [n]
    end
```

An unknown client id gets `known=0`, no keys and empty lists. With a fixed
`rtpPort` the server sends the mix to the peer address IP and `rtpPort` at once.

## Out of range and back

The beltpack loses radio contact. Nothing is torn down; nobody registers again.

```mermaid
sequenceDiagram
    participant C as Beltpack Anna
    participant S as Server
    C->>S: PING [40]
    S-->>C: 0 [40]
    Note over C: out of range
    C--xS: PING [41], PING [42] ...
    Note over C: user presses talk on Stage
    C--xS: TALK [45] target=Stage
    C--xS: TALK [46] target=Stage (retry, new id, every 1 s)
    Note over C: no response for 5 s: shows offline, keeps pinging and retrying
    Note over S: session kept (below sessionTimeoutS)
    Note over C: back in range
    C->>S: PING [52]
    S-->>C: 0 [52]
    Note over C: online again
    C->>S: RTP keepalive
    C->>S: TALK [53] target=Stage
    Note over S: 53 above stored id: Stage talk=1, mix updated
    S-->>C: 0 [53] keys
    Note over C: slot cleared, mic audio starts
```

While Anna is offline at the server (nothing from her for 5 s), her direct talk
does not dim anyone's mix and does not show in TALKERS.

If the NAT gave the beltpack a new port (or roaming a new IP) meanwhile, the
session follows it:

```mermaid
sequenceDiagram
    participant C as Beltpack Anna
    participant N as NAT
    participant S as Server
    Note over C: back in range, NAT mapping rebuilt
    C->>N: PING [52] clientId, instance
    N->>S: PING [52] from public IP, new port
    Note over S: clientId and instance match a live session and frame id 52 is the highest seen: peer address moved, logged
    S-->>N: 0 [52]
    N-->>C: 0 [52]
    C->>N: RTP keepalive
    N->>S: RTP from the same IP
    Note over S: mix goes to the new RTP address, SSRC and pending requests kept
```

A PING with an `instance` other than the session's gets 440 and the client
registers again (see [Server restart](#server-restart)).

## Duplicate request answered from the cache

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    C->>S: ADD-KEY [60] target=Cam
    Note over S: edits server.hcl, reloads, caches response for (Anna, instance, 60)
    S--xC: 0 [60] keys (lost)
    Note over C: no response after 1 s
    C->>S: ADD-KEY [60] target=Cam (same frame id)
    Note over S: (Anna, instance, 60) in cache: not applied again
    S-->>C: 0 [60] keys (same bytes)
    Note over S: entry dropped 10 s after the response
```

## JOIN an adhoc group

Cam is not one of Anna's keys.

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    C->>S: JOIN [3] target=Cam
    Note over S: Cam resolves to a group, not a key of Anna: adhoc key hear=1, talk=0, volume=100, saved in state.hcl
    S-->>C: 0 [3] keys: Stage, FOH, Ben, Cam (adhoc)
    Note over S: Anna now hears clients talking to Cam
    C->>S: LEAVE [4] target=Cam
    Note over S: hear=0, talk=0 is the group default: adhoc key removed
    S-->>C: 0 [4] keys: Stage, FOH, Ben
```

## TALK to a group and directly

Anna and Ben hear Stage. Cleo talks to Stage, then Ben talks directly to Anna.

```mermaid
sequenceDiagram
    participant A as Client Anna
    participant S as Server
    participant B as Client Ben
    participant C as Client Cleo
    C->>S: TALK [7] target=Stage
    S-->>C: 0 [7] keys
    C->>S: RTP audio
    S->>A: TALKERS [11] Cleo via group Stage
    S->>B: TALKERS [12] Cleo via group Stage
    A-->>S: 0 [11]
    B-->>S: 0 [12]
    S->>A: RTP mix: Cleo
    B->>S: TALK [20] target=Anna
    S-->>B: 0 [20] keys
    B->>S: RTP audio
    S->>A: TALKERS [13] Ben direct, Cleo via group Stage
    A-->>S: 0 [13]
    Note over S: Anna's mix: Ben at full level, Cleo lowered by dimDb
    S->>A: RTP mix: Ben + dimmed Cleo
    Note over S: Cleo does not hear Ben (talk is to Anna only), Ben never hears himself
    B->>S: TALK-STOP [21] (every key)
    S-->>B: 0 [21] keys
    S->>A: TALKERS [14] Cleo via group Stage
    A-->>S: 0 [14]
    Note over S: dim ends
```

If Anna had a key Ben with hear=0 (e.g. after LEAVE Ben), she would not hear
Ben's direct talk and Ben would not appear in her TALKERS. Ben's direct talk
dims Anna's mix only while Ben is online at the server.

## ADD-KEY and CONF-CHG

```mermaid
sequenceDiagram
    participant A as Client Anna
    participant S as Server
    participant B as Client Ben
    A->>S: ADD-KEY [15] target=Cam, position=2
    Note over S: add key "Cam" block to Anna in server.hcl (atomic write), reload
    alt valid
        S->>A: CONF-CHG [30] config, keys: Stage, Cam, FOH, Ben
        S->>B: CONF-CHG [31] config, keys
        S-->>A: 0 [15] keys: Stage, Cam, FOH, Ben
        A-->>S: 0 [30]
        B--xS: 0 [31] (lost)
        S->>B: CONF-CHG [31] (resent every 1 s, same id)
        B-->>S: 0 [31] (from B's cache if already applied)
    else edited config invalid
        Note over S: file not changed
        S-->>A: 460 [15] error, keys unchanged
    end
```

## Server restart

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    C->>S: PING [70]
    S-->>C: 0 [70]
    Note over S: server restarts: sessions, caches and frame ids lost, state.hcl kept
    C->>S: PING [71]
    S-->>C: 440 [71] no session
    C->>S: REGISTER [72] new ssrc, same instance
    Note over S: new session, hear and talk from state.hcl, keysRev 1
    S-->>C: 0 [72] config, keys (talk on Stage still on)
    Note over C: resets last applied TALKERS/CONF-CHG ids and keysRev, resolves pending slots against keys
    S->>C: TALKERS [1] current list
    C-->>S: 0 [1]
    C->>S: RTP keepalive or audio
```

## Crossing admin LEAVE and client JOIN

The admin removes Anna's hear on Stage while Anna turns it on again. The S→C
change applies at the server and leaves the stored client frame ids alone; the
client's JOIN (id above the stored one) is applied and wins.

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    Note over C: user joins Stage, slot hear/Stage pending
    Note over S: admin: Stage hear=0 for Anna, own slot pending
    C->>S: JOIN [80] target=Stage
    S->>C: LEAVE [90] target=Stage, keys (Stage hear=0)
    Note over C: hear/Stage covered by own slot: ignore it, answer 0
    C-->>S: 0 [90]
    Note over S: 80 above stored id: Stage hear=1, drop own slot
    S-->>C: 0 [80] keys (Stage hear=1)
    Note over C: slot cleared, adopts keys, both ends agree
```

Had the JOIN been skipped as older than a stored id, the server's LEAVE slot
would stay pending until Anna's 0 [90] arrives.

Reversed arrival: a delayed older command arrives after a newer one; it is not
applied.

```mermaid
sequenceDiagram
    participant C as Client Anna
    participant S as Server
    Note over C: user joins Stage, then leaves it
    C->>S: JOIN [5] target=Stage (delayed)
    C->>S: LEAVE [6] target=Stage
    Note over S: 6 above stored id: hear=0, stored id 6, keysRev 8
    S-->>C: 0 [6] keysRev=8, keys (Stage hear=0)
    Note over C: adopts hear=0
    Note over S: 5 below stored id 6: skipped
    S-->>C: 0 [5] keysRev=8, keys (Stage hear=0)
    Note over C: keysRev not higher: nothing to adopt
```

## RTP port change

```mermaid
sequenceDiagram
    participant C as Client
    participant N as NAT
    participant S as Server
    participant X as Other host
    C->>N: RTP (audio or keepalive)
    N->>S: RTP from public IP, port P
    S->>N: mix to public IP, P
    Note over N: RTP mapping rebuilt
    C->>N: RTP keepalive
    N->>S: RTP from public IP, port P2
    Note over S: same IP as the control peer address: mix now goes to P2
    X->>S: RTP with the client's SSRC from another IP
    Note over S: dropped and counted (rejected-source), mix stays on P2
```

## ALARM

```mermaid
sequenceDiagram
    participant A as Client Anna
    participant S as Server
    participant B as Client Ben
    A->>S: ALARM [19] target=Ben, duration=5
    S->>B: ALARM [7] from=Anna, duration=5
    S-->>A: 0 [19]
    B-->>S: 0 [7]
    Note over B: signals on its own hardware for 5 s
```

## WebSocket

```mermaid
sequenceDiagram
    participant W as Web client
    participant S as Server
    W->>S: TCP connect to controlPort
    W->>S: GET /raptor HTTP/1.1, Upgrade: websocket
    alt target is not /raptor
        S-->>W: HTTP/1.1 404, close
    else bad upgrade request
        S-->>W: HTTP/1.1 400, close
    else ok
        S-->>W: HTTP/1.1 101 Switching Protocols
    end
    W->>S: WS text: REGISTER [1] ... (one frame, no LF)
    S-->>W: WS text: 0 [1] ...
    Note over W,S: the connection is the peer address
```

After a reconnect the web client sends its next request on the new connection
with its live `clientId` and `instance`. The server moves the session there,
no new REGISTER (same rule as the NAT move above).
