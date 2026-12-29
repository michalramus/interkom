#pragma once

#include "config/ServerConfigV2.hpp"
#include "mix/AudioGraph.hpp"
#include "mix/Routing.hpp"
#include "server/v2/SessionTableV2.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace v2 {

// What ServerCoreV2 needs from the outside world; empty functions get the real ones.
struct ServerCoreV2Options {
    std::function<std::uint32_t()> makeRandomNumber; // server SSRCs
    std::function<void(const std::string& line)> writeLog;
};

// Turns v2 sessions and mixes into mix graph changes. Control thread only.
// Every live session of a known client over UDP gets a source and a listener; online only changes the mixes.
class ServerCoreV2 {
public:
    ServerCoreV2(const ServerSettings& settings, AudioGraph& audioGraph, ServerCoreV2Options options = {});

    // Moves the graph towards these sessions and mixes, with the settings' DSP and jitter; refused changes stay pending.
    void applySessions(const std::vector<SessionV2>& sessions, const Routing& routing);
    // Retries pending changes, points learned-port listeners at their client's RTP and logs rejected sources once.
    void onTick();
    bool hasPendingChanges() const { return hasPendingChanges_; }
    // Where the client's mix goes, empty while the port is not learned yet.
    std::optional<UdpEndpoint> getListenerEndpoint(const std::string& clientId) const;
    // Clients that get a source and a listener, sorted.
    std::vector<std::string> getSessionClientIds() const;

private:
    // Moves the graph towards the wanted sessions and routing.
    void applyChanges();
    void updateListenerEndpoints();
    // True when the graph's source for the client belongs to the given session generation.
    bool isAppliedSourceCurrent(const std::string& clientId, std::uint64_t generation) const;
    // Logs a refused graph change once per session generation.
    void logGraphFailure(std::map<std::string, std::uint64_t>& loggedGenerations, const std::string& clientId,
                         std::uint64_t generation, const char* what);
    void clearClientBookkeeping(const std::string& clientId);
    JitterConfig getSessionJitter(const SessionV2& session) const;
    // A random non-zero server SSRC that no client or other listener uses.
    std::uint32_t makeUniqueServerSsrc();

    const ServerSettings& settings_;
    AudioGraph& audioGraph_;
    ServerCoreV2Options options_;
    std::map<std::string, SessionV2> wantedSessions_;
    std::optional<Routing> wantedRouting_;
    std::optional<Routing> appliedRouting_;
    std::map<std::string, std::uint64_t> appliedSourceGenerations_;
    std::map<std::string, JitterConfig> appliedJitterConfigs_;
    std::map<std::string, InputDspConfig> appliedInputDsps_;
    std::map<std::string, OutputDspConfig> appliedOutputDsps_;
    std::map<std::string, std::uint64_t> appliedListenerGenerations_;
    std::map<std::string, std::uint64_t> loggedRejectedGenerations_;
    std::map<std::string, std::uint64_t> loggedSourceFailureGenerations_;
    std::map<std::string, std::uint64_t> loggedSourceRemovalFailureGenerations_;
    std::map<std::string, std::uint64_t> loggedListenerFailureGenerations_;
    std::map<std::string, std::uint32_t> listenerServerSsrcs_;
    std::map<std::string, UdpEndpoint> listenerEndpoints_;
    bool hasPendingChanges_ = false;
};

} // namespace v2
