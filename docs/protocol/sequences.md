# Sequences

Arrow labels are short forms, not frames: `REGISTER [1]` is a REGISTER request
with frame id 1, `0 [1]` its response with code 0. Full frames:
[commands.md](commands.md).

Contents: [Registration](#registration), [NAT port change](#nat-port-change), [Ping, server restart, no session](#ping-server-restart-no-session), [TCP drop without BYE](#tcp-drop-without-bye), [Mute with retry](#mute-with-retry-across-a-wifi-drop), [Crossing mute](#crossing-mute), [Config reload](#config-reload-and-conf-chg), [SEND-TO](#send-to), [ALARM](#alarm), [WebSocket upgrade](#websocket-upgrade).

## Registration

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    C->>S: TCP connect
    C->>S: REGISTER [1] type, clientId, ssrc, link, appVersion, instance (rtpPort only if fixed)
    alt ssrc used by a session of another client id
        Note over S: conflict checked first, no session exists
        S-->>C: 409 [1]
        C->>S: REGISTER [2] new ssrc
    end
    Note over S: new session in memory: clientId, ssrc, TCP peer IP, fixed rtpPort if sent
    alt known client id
        S-->>C: 0 [n] serverRtpPort, versions, known=1, config, groups with mute/deaf/volume, clients
    else unknown client id
        Note over S: log, record in DB
        S-->>C: 0 [n] serverRtpPort, versions, known=0, config, groups and clients empty
    end
    alt learned port (no rtpPort)
        Note over S: sends this client nothing yet
        C->>S: RTP keepalive (no payload) from client port P
        Note over S: source IP = TCP peer IP: mix goes to source IP and P
    end
    C->>S: RTP audio to serverRtpPort, SSRC from REGISTER (only if unmuted somewhere)
    loop every 5 s while no audio is sent (also while muted)
        C->>S: RTP keepalive
    end
    S->>C: RTP mix to the learned address, or TCP peer IP and rtpPort if fixed (unless deaf or nothing to hear)
```

## NAT port change

```mermaid
sequenceDiagram
    participant C as Client
    participant N as NAT
    participant S as Server
    participant X as Other host
    C->>N: RTP (audio or keepalive)
    N->>S: RTP from public IP, port P
    S->>N: mix to public IP, P
    N->>C: mix
    Note over N: mapping expires or is rebuilt
    C->>N: RTP keepalive
    N->>S: RTP from public IP, port P2
    Note over S: same IP as the TCP connection: log, mix now goes to P2
    S->>N: mix to public IP, P2
    X->>S: RTP with the client's SSRC from another IP
    Note over S: dropped and counted (rejected-source), mix stays on P2
```

With a fixed `rtpPort` the server never follows the source port; packets from
another IP are still dropped.

## Ping, server restart, no session

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    loop every ping.intervalMs
        C->>S: PING [n] clientId
        S-->>C: 0 [n]
    end
    Note over S: server restarts, all sessions lost
    C--xS: TCP broken
    loop every 1 s until connected
        C->>S: TCP connect
    end
    C->>S: REGISTER [n] new ssrc
    S-->>C: 0 [n] serverRtpPort, config
    Note over C,S: later: session dropped while TCP stays open
    C->>S: PING [7] clientId
    S-->>C: 440 [7] no session
    C->>S: close, TCP connect
    C->>S: REGISTER [8] new ssrc
    S-->>C: 0 [8] serverRtpPort, config
```

## TCP drop without BYE

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    C--xS: TCP broken, no BYE
    Note over S: session kept: SSRC, RTP sending, until re-register or 5 min without PING
    C->>S: TCP connect
    C->>S: REGISTER [9] new ssrc
    Note over S: replaces the kept session, forgets old ssrc and SEND-TO
    S-->>C: 0 [9] serverRtpPort, config
    Note over C: re-sends active SEND-TO if the user still holds it
    C->>S: SEND-TO [10] group=foh, exclusive=1
    S-->>C: 0 [10]
```

## Mute with retry across a wifi drop

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    Note over C: user mutes group stage
    C-xS: MUTE [20] group=stage (wifi down)
    C-xS: MUTE [21] group=stage, after 1 s
    C-xS: PING, MUTE retries, no response
    Note over C: no response for 5 s: connection broken
    Note over S: meanwhile config reloaded, group foh removed
    C->>S: TCP connect
    C->>S: REGISTER [22] new ssrc, same instance
    Note over S: replaces old session, closes old connection, RTP reset, stored frame ids kept
    S-->>C: 0 [22] groups=stage, groups.stage.mute=0
    Note over C: pending slot mute/stage kept (stage still in groups), pending wins over mute=0
    C->>S: MUTE [23] group=stage
    Note over S: DB: stage mute=1, mix updated
    S-->>C: 0 [23]
    Note over C: confirmed, slot cleared, stops RTP if muted everywhere
```

## Crossing mute

The C→S command with the highest client frame id wins; the server's DB holds the
result and both ends converge to it. The server sent UNMUTE at the same time the
client sent MUTE for the same group. The S→C change applies at the server and
leaves the stored client frame ids alone, so the client's MUTE [3] (higher than
the stored id) is applied.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    Note over C: user mutes stage, slot mute/stage pending
    Note over S: admin unmutes stage, own slot pending
    C->>S: MUTE [3] group=stage
    S->>C: UNMUTE [8] group=stage
    Note over C: stage covered by own slot: ignore, answer 0
    C-->>S: 0 [8]
    Note over S: [3] above stored id: DB stage mute=1, drop own slot
    S-->>C: 0 [3] groups, groups.stage.mute=1, groups.foh.mute=...
    Note over C: slot cleared, adopts mute state of all groups, both ends converge
```

Reversed arrival: the retry of an older command arrives after a newer one
(old connection still delivering). The older one is not applied.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    Note over C: user mutes stage, then unmutes it
    C->>S: MUTE [5] group=stage (retry, delayed)
    C->>S: UNMUTE [6] group=stage
    S-->>C: 0 [6] groups, groups.stage.mute=0
    Note over S: [6] above stored id: DB stage mute=0, stored id 6
    S-->>C: 0 [5] groups, groups.stage.mute=0
    Note over S: [5] below stored id 6: ignored, current state returned
    Note over C: adopts mute=0, both ends converge
```

Partial overlap: the server sends UNMUTE without `group` while the client's slot
mute/stage is pending.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    Note over C: user mutes stage, slot mute/stage pending
    C->>S: MUTE [3] group=stage
    S->>C: UNMUTE [8] (all groups)
    Note over C: applies foh mute=0, stage covered by slot, answers 0
    C-->>S: 0 [8]
    Note over S: DB stage mute=1, foh mute=0
    S-->>C: 0 [3] groups, groups.stage.mute=1, groups.foh.mute=0
    Note over C: slot cleared, adopts state, both ends converge
```

## Config reload and CONF-CHG

```mermaid
sequenceDiagram
    participant A as Admin tool
    participant S as Server
    participant C1 as Client 1
    participant C2 as Client 2
    A->>S: RELOAD [1]
    Note over S: load and validate config file
    alt valid
        Note over S: apply, clean removed clients from DB, rebuild mix
        S->>C1: CONF-CHG [5] full config
        S->>C2: CONF-CHG [9] full config
        S-->>A: 0 [1]
        C1-->>S: 0 [5]
        C2-->>S: 0 [9]
    else invalid
        Note over S: keep old config, log error
        S-->>A: 460 [1] error=file:line: message
    end
    Note over S: file watcher change: same as RELOAD, without a response
```

## SEND-TO

```mermaid
sequenceDiagram
    participant A as Client Anna
    participant S as Server
    participant B as Client Ben
    Note over A: user holds talk to Ben
    A->>S: SEND-TO [10] client=Ben, exclusive=1
    S-->>A: 0 [10]
    A->>S: RTP
    S->>B: RTP mix with Anna (Anna's groups do not hear her)
    Note over A: user releases
    A->>S: SEND-STOP [11]
    S-->>A: 0 [11]
    Note over S: Anna back to normal group mix (by her mute state)
```

## ALARM

```mermaid
sequenceDiagram
    participant A as Client Anna
    participant S as Server
    participant B as Client Ben
    A->>S: ALARM [15] client=Ben, duration=5
    S->>B: ALARM [7] from=Anna, duration=5
    S-->>A: 0 [15]
    B-->>S: 0 [7]
    Note over B: signals on its own hardware for 5 s
    A->>S: ALARM [16] client=Ben, duration=0
    S->>B: ALARM [8] from=Anna, duration=0
    S-->>A: 0 [16]
    B-->>S: 0 [8]
    Note over B: signal stops
```

## WebSocket upgrade

```mermaid
sequenceDiagram
    participant W as Web client
    participant S as Server
    W->>S: TCP connect
    W->>S: GET /raptor HTTP/1.1, Upgrade: websocket
    Note over S: first bytes "GET " means HTTP, "RAPTOR:" means raw
    alt target is not /raptor
        S-->>W: HTTP/1.1 404, close
    else bad upgrade request
        S-->>W: HTTP/1.1 400, close
    else ok
        S-->>W: HTTP/1.1 101 Switching Protocols
    end
    W->>S: WS text: REGISTER [1] ... (one frame, no LF)
    S-->>W: WS text: 0 [1] ...
    Note over W,S: from here identical to raw TCP
```
