#pragma once

#include "mix/AudioGraph.hpp"

#include <map>
#include <optional>
#include <string>

// Records the graph a MixEngine would hold; refuses the next refusedCallCount calls.
struct FakeGraph : AudioGraph {
    struct SourceRecord {
        std::uint32_t ssrc = 0;
        JitterConfig jitter;
    };
    struct ListenerRecord {
        UdpEndpoint endpoint;
        std::uint32_t serverSsrc = 0;
    };

    std::map<std::string, SourceRecord> sources;
    std::map<std::string, ListenerRecord> listeners;
    std::optional<Routing> latestRouting;
    int refusedCallCount = 0;

    bool isRefused() {
        if (refusedCallCount == 0) return false;
        --refusedCallCount;
        return true;
    }
    bool addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                   const InputDspConfig&) override {
        if (isRefused() || sources.contains(clientId)) return false;
        sources[clientId] = {ssrc, jitterConfig};
        return true;
    }
    bool removeSource(const std::string& clientId) override { return !isRefused() && sources.erase(clientId) == 1; }
    bool addListener(const std::string& clientId, const UdpEndpoint& endpoint, std::uint32_t serverSsrc,
                     const OutputDspConfig&) override {
        if (isRefused() || listeners.contains(clientId)) return false;
        listeners[clientId] = {endpoint, serverSsrc};
        return true;
    }
    bool removeListener(const std::string& clientId) override { return listeners.erase(clientId) == 1; }
    bool applyRouting(const Routing& routing) override {
        if (isRefused()) return false;
        latestRouting = routing;
        return true;
    }
};
