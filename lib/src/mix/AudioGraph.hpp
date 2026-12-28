#pragma once

#include "dsp/DspConfig.hpp"
#include "jitter/JitterBuffer.hpp"
#include "mix/Routing.hpp"
#include "rtp/RtpDemuxReceiver.hpp"

#include <cstdint>
#include <string>

// The mix graph as the control side changes it; MixEngine is the real one.
// Every call returns false, nothing changed, if it could not be applied (see MixEngine).
class AudioGraph {
  public:
    virtual ~AudioGraph() = default;
    virtual bool addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                           const InputDspConfig& inputDsp) = 0;
    virtual bool removeSource(const std::string& clientId) = 0;
    virtual bool addListener(const std::string& clientId, const UdpEndpoint& endpoint, std::uint32_t serverSsrc,
                             const OutputDspConfig& outputDsp) = 0;
    virtual bool removeListener(const std::string& clientId) = 0;
    virtual bool applyRouting(const Routing& routing) = 0;
};
