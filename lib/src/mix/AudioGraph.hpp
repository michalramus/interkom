#pragma once

#include "dsp/DspConfig.hpp"
#include "jitter/JitterBuffer.hpp"
#include "mix/Routing.hpp"
#include "rtp/UdpSocket.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

// The mix graph as the control side changes it; MixEngine is the real one.
// Every call returns false, nothing changed, if it could not be applied (see MixEngine).
class AudioGraph {
  public:
    virtual ~AudioGraph() = default;
    // Only packets from peerAddress's IP are taken; its port is ignored.
    virtual bool addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                           const InputDspConfig& inputDsp, const UdpEndpoint& peerAddress) = 0;
    virtual bool removeSource(const std::string& clientId) = 0;
    // A listener without endpoint gets nothing until setListenerEndpoint().
    virtual bool addListener(const std::string& clientId, const std::optional<UdpEndpoint>& endpoint,
                             std::uint32_t serverSsrc, const OutputDspConfig& outputDsp) = 0;
    virtual bool removeListener(const std::string& clientId) = 0;
    virtual bool setListenerEndpoint(const std::string& clientId, const UdpEndpoint& endpoint) = 0;
    virtual bool applyRouting(const Routing& routing) = 0;
    // False if the client is unknown or a DSP stage had no free slot yet.
    virtual bool updateDsp(const std::string& clientId, const InputDspConfig& inputDsp) = 0;
    virtual bool updateOutputDsp(const std::string& clientId, const OutputDspConfig& outputDsp) = 0;
    // Where the source's latest accepted packet came from; empty before the first one.
    virtual std::optional<UdpEndpoint> getSourceEndpoint(const std::string& clientId) const = 0;
    // Where the source's latest packet from another IP came from; empty if there was none.
    virtual std::optional<UdpEndpoint> getRejectedSourceEndpoint(const std::string& clientId) const = 0;
    // When the source's latest accepted packet came in; empty before the first one.
    virtual std::optional<std::chrono::steady_clock::time_point> getLastRtpTime(const std::string& clientId) const = 0;
};
