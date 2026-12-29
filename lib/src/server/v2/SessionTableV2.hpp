#pragma once

#include "control/ControlTypes.hpp"
#include "control/PeerRef.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace v2 {

// The kind of state a state command sets.
enum class StateKind { Hear, Talk, Volume };

// One registered client (docs/protocol/README.md, Session lifecycle).
struct SessionV2 {
    control::SessionKey key;
    std::string name; // empty for an unknown client
    bool isKnown = false;
    std::uint32_t ssrc = 0;
    control::PeerRef peer;
    std::optional<std::uint16_t> rtpPort; // fixed client RTP port
    std::string link;
    std::string type;
    std::uint64_t generation = 0;    // new for every REGISTER and every move to another IP
    std::uint32_t highestFrameId = 0; // highest request frame id seen from this session
    control::SteadyTime lastControlTime;
};

// Outcome of a REGISTER.
struct RegisterOutcome {
    bool isSsrcConflict = false;
    bool isNewInstance = false;          // the client's frame ids and keysRev were reset
    std::vector<SessionV2> endedSessions; // replaced sessions and sessions of other clients at the same peer
};

// Where an RTP packet of a client last arrived, if one did.
using LastRtpTimeFunction = std::function<std::optional<control::SteadyTime>(const std::string& clientId)>;

// Sessions keyed by client id and instance, plus per client id what survives sessions in memory:
// the latest instance, keysRev and the highest applied client frame ids. Control thread only.
class SessionTableV2 {
public:
    // Replaces the client's session; refused if another client's session holds the SSRC.
    RegisterOutcome registerSession(SessionV2 session, control::SteadyTime now);
    // The live session, or null.
    const SessionV2* findSession(const control::SessionKey& key) const;
    const SessionV2* findSessionByClientId(const std::string& clientId) const;
    const SessionV2* findSessionByName(const std::string& name) const;
    // Marks a request of the session; it moves the peer only on a frame id above every one seen. Null without session.
    const SessionV2* touchSession(const control::SessionKey& key, const control::PeerRef& peer, std::uint32_t frameId,
                                  control::SteadyTime now);
    std::optional<SessionV2> removeSession(const control::SessionKey& key);
    // Ends sessions without control datagram and RTP packet for the timeout.
    std::vector<SessionV2> removeExpired(control::SteadyTime now, std::chrono::milliseconds timeout,
                                         const LastRtpTimeFunction& getLastRtpTime);
    std::vector<SessionV2> removeAll();
    // Any control or RTP datagram within the online window.
    bool isOnline(const SessionV2& session, control::SteadyTime now, const LastRtpTimeFunction& getLastRtpTime) const;
    std::vector<SessionV2> getSessions() const;
    // Marks the session's client as known or unknown after a reload.
    void setClientName(const std::string& clientId, std::string name);

    std::uint32_t getKeysRev(const std::string& clientId) const;
    // Goes up by one on every change of the client's key state.
    void increaseKeysRev(const std::string& clientId);
    // Whether a client frame id is not below the stored one; for talk also not below the all-targets id.
    bool isFrameIdCurrent(const std::string& clientId, StateKind kind, const std::string& target, std::uint32_t frameId) const;
    void storeFrameId(const std::string& clientId, StateKind kind, const std::string& target, std::uint32_t frameId);
    // TALK-STOP without target.
    void storeTalkAllFrameId(const std::string& clientId, std::uint32_t frameId);

    static constexpr std::chrono::milliseconds kOnlineWindow{5000};

private:
    // What the server keeps per client id across sessions.
    struct ClientMemory {
        std::string instance;
        std::uint32_t keysRev = 1;
        std::map<std::pair<StateKind, std::string>, std::uint32_t> frameIds;
        std::uint32_t talkAllFrameId = 0;
    };

    SessionV2* findMutableSession(const control::SessionKey& key);
    control::SteadyTime getLastActivity(const SessionV2& session, const LastRtpTimeFunction& getLastRtpTime) const;

    std::map<std::string, SessionV2> sessionsByClientId_;
    std::map<std::string, ClientMemory> memoriesByClientId_;
    std::uint64_t nextGeneration_ = 1;
};

} // namespace v2
