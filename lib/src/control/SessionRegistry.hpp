#pragma once

#include "control/ControlTypes.hpp"
#include "protocol/Frame.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace control {

// Extra response codes used by the session layer.
namespace code {
constexpr std::uint32_t kConflict = 409;
constexpr std::uint32_t kInvalidArgument = 422;
constexpr std::uint32_t kNoSession = 440;
} // namespace code

enum class ClientType { Desktop, Hardware, Web };
enum class LinkType { Ethernet, Wifi };
enum class StateKind { Mute, Deaf };

// The validated args of a REGISTER request.
struct RegisterRequest {
    ClientType type = ClientType::Desktop;
    std::string clientId;
    std::optional<std::uint16_t> rtpPort; // fixed mix port; empty means learned from the client's RTP
    std::uint32_t ssrc = 0;
    LinkType link = LinkType::Ethernet;
    std::string appVersion;
    std::string instance;
};

struct RegisterParseResult {
    std::optional<RegisterRequest> request;
    std::string errorMessage; // set when request is empty
};

// Reads and checks the REGISTER args; a failure is answered 422.
RegisterParseResult parseRegisterArgs(const protocol::Frame& request);

// One client's session, bound to the client id, not to the socket.
struct Session {
    std::string clientId;
    std::optional<ConnectionId> connectionId; // empty after a TCP close without BYE
    std::string peerAddress;                  // TCP peer IP; the only IP the client's RTP is accepted from
    ClientType type = ClientType::Desktop;
    std::optional<std::uint16_t> rtpPort;     // fixed mix port; empty means learned from the client's RTP
    std::uint32_t ssrc = 0;
    LinkType link = LinkType::Ethernet;
    std::string appVersion;
    std::string instance;
    bool isKnown = false;
    SteadyTime lastPingTime{};
    std::uint64_t sessionNumber = 0; // unique per REGISTER, tells a replaced session apart
};

struct RegisterOutcome {
    std::uint32_t responseCode = protocol::code::kOk; // 0 or 409
    std::optional<Session> session;                   // the new session on 0
    std::optional<Session> replacedSession;           // the old session of this client id, to tear down
    bool isInstanceChanged = false;                   // stored client frame ids were cleared
};

// In-memory sessions and the per-client frame-id store; no I/O, time is passed in.
class SessionRegistry {
public:
    using KnownClientPredicate = std::function<bool(const std::string& clientId)>;

    SessionRegistry(std::chrono::seconds sessionTimeout, KnownClientPredicate isKnownClient);

    // Creates or replaces the session of request.clientId on this connection.
    RegisterOutcome registerClient(ConnectionId connectionId,
                                   const RegisterRequest& request,
                                   const std::string& peerAddress,
                                   SteadyTime now);
    // Refreshes the session if it belongs to this connection; returns 0 or 440.
    std::uint32_t pingClient(ConnectionId connectionId, const std::string& clientId, SteadyTime now);
    // Ends the session of this connection if clientId matches; empty means 440.
    std::optional<Session> endSession(ConnectionId connectionId, const std::string& clientId);
    // Unbinds the connection from its session; the session itself stays.
    void detachConnection(ConnectionId connectionId);
    // Removes and returns the sessions without PING for longer than the timeout.
    std::vector<Session> expireSessions(SteadyTime now);

    // Sessions whose client became known or unknown since they registered; their flag is updated.
    struct KnownChanges {
        std::vector<Session> becameKnown;
        std::vector<Session> becameUnknown;
    };
    KnownChanges refreshKnownFlags();
    // Every session, sorted by client id.
    std::vector<Session> getSessions() const;

    const Session* findSession(const std::string& clientId) const;
    const Session* findSessionByConnection(ConnectionId connectionId) const;
    std::size_t getSessionCount() const { return sessionsByClient_.size(); }

    // Highest applied client frame id per (client, state kind, group).
    std::optional<std::uint32_t> getHighestFrameId(const std::string& clientId, StateKind kind, const std::string& gid) const;
    void setHighestFrameId(const std::string& clientId, StateKind kind, const std::string& gid, std::uint32_t frameId);

private:
    struct ClientFrameIds {
        std::string instance;
        std::map<std::pair<StateKind, std::string>, std::uint32_t> highestByKindAndGroup;
    };

    std::chrono::seconds sessionTimeout_;
    KnownClientPredicate isKnownClient_;
    std::map<std::string, Session> sessionsByClient_;
    std::map<ConnectionId, std::string> clientByConnection_;
    std::map<std::string, ClientFrameIds> frameIdsByClient_;
    std::uint64_t nextSessionNumber_ = 1;
};

} // namespace control
