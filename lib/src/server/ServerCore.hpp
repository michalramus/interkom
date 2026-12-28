#pragma once

#include "config/ServerConfigFile.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "mix/AudioGraph.hpp"
#include "state/StateDb.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// What ServerCore needs from the outside world; empty functions get the real ones.
struct ServerCoreOptions {
    std::function<std::uint32_t()> makeRandomNumber; // server SSRCs
    std::function<StateTime()> getNow;               // unknown client timestamps
    std::function<void(const std::string& line)> writeLog;
};

// Turns session changes into mix graph changes, REGISTER answers and state DB records.
// Control thread only. Known clients get a source and a listener; unknown ones are only recorded.
class ServerCore : public control::ServerHooks {
public:
    ServerCore(const ServerSettings& settings, StateDb& stateDb, AudioGraph& audioGraph, ServerCoreOptions options = {});

    void onSessionStarted(const control::Session& session) override;
    void onSessionEnded(const control::Session& session, control::SessionEndReason reason) override;
    control::FrameArgs buildRegisterResponseArgs(const control::Session& session) override;
    void onUnknownClient(const control::Session& session) override;

    // The client config keys of the REGISTER 0 response and of CONF-CHG.
    control::FrameArgs buildClientConfigArgs(const control::Session& session);
    // Applies settings that changed in place: clients that became known get a source and listener, clients that became
    // unknown lose them; changed jitter and DSP reach the graph and SEND-TOs to removed targets end.
    void onSettingsReloaded(const std::vector<control::Session>& becameKnown, const std::vector<control::Session>& becameUnknown);
    // Recomputes the routing after a state change.
    void updateRouting() { applyChanges(); }
    // Makes this the sender's only active SEND-TO; it ends with the sender's session.
    void setSendTo(const RoutingSendTo& sendTo);
    void clearSendTo(const std::string& senderId);
    // Applies graph changes that could not be applied yet; call on every control tick.
    void retryPendingChanges();
    bool hasPendingChanges() const { return hasPendingChanges_; }
    // Points each learned-port listener at where its client's RTP comes from and logs rejected sources once per
    // session; call on every control tick.
    void updateListenerEndpoints();
    // Where the client's mix goes, empty while the port is not learned yet.
    std::optional<UdpEndpoint> getListenerEndpoint(const std::string& clientId) const;
    // Known clients with an active session, sorted.
    std::vector<std::string> getSessionClientIds() const;

private:
    // A session as the mix graph should have it; a new generation means a fresh source and listener.
    struct WantedClient {
        control::Session session;
        std::uint64_t generation = 0;
    };

    // Moves the graph towards the wanted clients; refused changes stay pending.
    void applyChanges();
    // True when the graph's source for the client belongs to the given session generation.
    bool isAppliedSourceCurrent(const std::string& clientId, std::uint64_t generation) const;
    // Logs a refused graph change once per client session generation.
    void logAddFailure(std::map<std::string, std::uint64_t>& loggedGenerations, const std::string& clientId,
                       std::uint64_t generation, const char* what);
    // Forgets what was logged or failed for the client.
    void clearClientBookkeeping(const std::string& clientId);
    JitterConfig getSessionJitter(const control::Session& session) const;
    // A random server SSRC that no client or other listener uses.
    std::uint32_t makeUniqueServerSsrc();

    const ServerSettings& settings_;
    StateDb& stateDb_;
    AudioGraph& audioGraph_;
    ServerCoreOptions options_;
    std::uint64_t nextGeneration_ = 1;
    std::map<std::string, WantedClient> wantedClients_;
    std::map<std::string, std::uint64_t> appliedSourceGenerations_;
    std::map<std::string, JitterConfig> appliedJitterConfigs_;
    std::map<std::string, InputDspConfig> appliedInputDsps_;
    std::map<std::string, OutputDspConfig> appliedOutputDsps_;
    std::map<std::string, std::uint64_t> appliedListenerGenerations_;
    std::map<std::string, std::uint64_t> failedClientGenerations_;
    std::map<std::string, std::uint64_t> loggedRejectedGenerations_;
    std::map<std::string, std::uint64_t> loggedSourceFailureGenerations_;
    std::map<std::string, std::uint64_t> loggedListenerFailureGenerations_;
    std::map<std::string, std::uint32_t> listenerServerSsrcs_;
    std::map<std::string, UdpEndpoint> listenerEndpoints_;
    std::map<std::string, RoutingSendTo> sendTosBySender_;
    bool hasPendingChanges_ = false;
};
