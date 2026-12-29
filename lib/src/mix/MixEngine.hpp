#pragma once

#include "Mixer.hpp"
#include "audio/AudioConfig.hpp"
#include "dsp/DspChain.hpp"
#include "dsp/DspConfig.hpp"
#include "jitter/JitterBuffer.hpp"
#include "mix/AudioGraph.hpp"
#include "mix/Routing.hpp"
#include "rtp/RtpDemuxReceiver.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Settings of a MixEngine.
struct MixEngineConfig {
    AudioConfig audio;
    std::uint8_t payloadType = 96; // RTP payload type of the mixes sent
};

// The server's audio core: one jitter buffer and input DSP chain per source, one
// mixer, output limiter and RTP packetiser per listener, all on one demux socket.
//
// Threads: one control thread calls everything except tick(); one mix thread
// calls tick(), which never allocates, locks or waits. Objects taken out on the
// control thread are freed there once a tick that started after the removal has
// finished (see README, Mix engine).
// Control calls that change mixes return false, nothing changed, while some
// mixer has no free layout slot yet; retry after a tick.
class MixEngine : public AudioGraph {
  public:
    // receiver must outlive the engine; it may already be running.
    MixEngine(RtpDemuxReceiver& receiver, const MixEngineConfig& config);
    // The mix thread must have stopped.
    ~MixEngine() override;
    MixEngine(const MixEngine&) = delete;
    MixEngine& operator=(const MixEngine&) = delete;

    // Control thread. False if the client already is a source or the SSRC cannot be registered.
    // Packets from other IPs than peerAddress's are dropped and counted.
    bool addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                   const InputDspConfig& inputDsp, const UdpEndpoint& peerAddress) override;
    // Control thread. False if the client is no source.
    bool removeSource(const std::string& clientId) override;

    // Control thread. serverSsrc identifies the mix sent to this listener; without endpoint nothing is sent.
    bool addListener(const std::string& clientId, const std::optional<UdpEndpoint>& endpoint, std::uint32_t serverSsrc,
                     const OutputDspConfig& outputDsp) override;
    bool removeListener(const std::string& clientId) override;
    // Control thread. Sends the listener's mix to endpoint from the next tick on; false if the client is no listener.
    bool setListenerEndpoint(const std::string& clientId, const UdpEndpoint& endpoint) override;
    // Control thread.
    std::optional<UdpEndpoint> getSourceEndpoint(const std::string& clientId) const override;
    // Control thread.
    std::optional<UdpEndpoint> getRejectedSourceEndpoint(const std::string& clientId) const override;
    // Control thread.
    std::optional<std::chrono::steady_clock::time_point> getLastRtpTime(const std::string& clientId) const override;
    // Control thread. Packets with the source's SSRC from another IP, 0 if unknown.
    std::uint64_t getRejectedPacketCount(const std::string& clientId) const;

    // Control thread. Publishes every listener's mix; silent listeners get no RTP.
    bool applyRouting(const Routing& routing) override;

    // Control thread. False if the client is unknown or a DSP stage had no free slot (retry after a tick).
    bool updateDsp(const std::string& clientId, const InputDspConfig& inputDsp) override;
    bool updateOutputDsp(const std::string& clientId, const OutputDspConfig& outputDsp) override;

    // Control thread. Frees what the mix thread no longer reads; every control call does it too.
    void releaseRetired();

    // Mix thread. Mixes, limits and sends one chunk to every listener that hears someone.
    void tick();

    // Control thread. Packets sent to the listener, 0 if unknown.
    std::uint64_t getSentPacketCount(const std::string& clientId) const;
    // Any thread. Packets whose SSRC is not a source.
    std::uint64_t getUnknownSsrcCount() const;
    // Control thread. The source's jitter buffer numbers, if it is a source.
    std::optional<JitterBuffer::Stats> getJitterStats(const std::string& clientId) const;

  private:
    struct Source;
    struct Listener;
    // What the mix thread walks each tick; replaced whole on every change.
    struct Snapshot {
        std::vector<Source*> sources;
        std::vector<Listener*> listeners;
    };
    // Something removed, kept until the tick it may be in has finished.
    struct Retired {
        std::uint64_t startedTick = 0;
        std::unique_ptr<Source> source;
        std::unique_ptr<Listener> listener;
        std::unique_ptr<Snapshot> snapshot;
    };

    // Builds every listener's layout from the latest routing; false, nothing published, if a mixer is busy.
    bool publishLayouts();
    void publishSnapshot();
    // Mix thread. Pulls, packetises and sends the listener's chunk, unless it is silent.
    void sendMix(Listener& listener, std::uint64_t tickNumber);
    // Last tick the mix thread may still be in with the old state.
    std::uint64_t getStartedTick() const;
    void retire(Retired retired);

    RtpDemuxReceiver& receiver_;
    MixEngineConfig config_;
    std::map<std::string, std::unique_ptr<Source>> sourcesById_;
    std::map<std::string, std::unique_ptr<Listener>> listenersById_;
    std::optional<Routing> latestRouting_;
    std::unique_ptr<Snapshot> latestSnapshot_;
    std::vector<Retired> retiredItems_;

    std::atomic<const Snapshot*> snapshot_{nullptr};
    std::atomic<std::uint64_t> startedTickCount_{0};
    std::atomic<std::uint64_t> finishedTickCount_{0};
};
