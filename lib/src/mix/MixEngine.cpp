#include "mix/MixEngine.hpp"

#include "Converters.hpp"
#include "rtp/RtpPacket.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace {

bool isSameLayout(const std::vector<Mixer::Entry>& left, const std::vector<Mixer::Entry>& right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end(),
                      [](const Mixer::Entry& a, const Mixer::Entry& b) { return a.input == b.input && a.weight == b.weight; });
}

} // namespace

// One client's microphone: jitter buffer, then input DSP.
struct MixEngine::Source {
    Source(const AudioConfig& audio, const JitterConfig& jitterConfig, std::uint32_t sourceSsrc,
           const UdpEndpoint& sourcePeerAddress)
        : jitter(audio, jitterConfig), dsp(jitter, audio.sampleRate), ssrc(sourceSsrc), peerAddress(sourcePeerAddress) {}

    // Receive thread. Drops packets from other IPs, learns the endpoint, feeds audio unless it is a keepalive.
    void receivePacket(const RtpPacket& packet, const UdpEndpoint& sourceEndpoint) {
        if (!isSameAddress(sourceEndpoint, peerAddress)) {
            rejectedEndpoint.store(packEndpoint(sourceEndpoint), std::memory_order_relaxed);
            rejectedPacketCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        // Ticks are stored first so a reader that sees the endpoint also sees its time.
        lastPacketTicks.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
        latestEndpoint.store(packEndpoint(sourceEndpoint), std::memory_order_release);
        if (packet.frames > 0) {
            jitter.add(packet.timestamp, packet.samples.data(), packet.frames, packet.isTalkspurtStart);
        }
    }

    JitterBuffer jitter;
    DspChain dsp;
    std::uint32_t ssrc;
    const UdpEndpoint peerAddress;
    std::atomic<std::uint64_t> latestEndpoint{0};   // packed endpoint, 0 for none
    std::atomic<std::uint64_t> rejectedEndpoint{0}; // packed endpoint, 0 for none
    std::atomic<std::uint64_t> rejectedPacketCount{0};
    std::atomic<std::chrono::steady_clock::rep> lastPacketTicks{0}; // steady clock ticks of the latest accepted packet, 0 for none
};

// One client's mix: mixer, output DSP, then RTP.
struct MixEngine::Listener {
    Listener(const AudioConfig& audio, std::uint32_t listenerSsrc, std::uint8_t payloadType)
        : mixer(audio.framesPerChunk), output(mixer, audio.sampleRate), serverSsrc(listenerSsrc),
          packetizer(listenerSsrc, payloadType, narrowed<std::uint16_t>(audio.framesPerChunk)) {}

    Mixer mixer;
    DspChain output;
    std::atomic<std::uint64_t> endpoint{0}; // packed endpoint the mix thread sends to, 0 for nowhere
    std::uint32_t serverSsrc;
    std::vector<Mixer::Entry> publishedLayout; // control thread
    std::atomic<bool> isSilent{true};
    std::atomic<std::uint64_t> sentPacketCount{0};

    RtpPacketizer packetizer; // mix thread only
};

MixEngine::MixEngine(RtpDemuxReceiver& receiver, const MixEngineConfig& config)
    : receiver_(receiver), config_(config) {
    publishSnapshot();
}

MixEngine::~MixEngine() {
    for (const auto& [clientId, source] : sourcesById_) {
        receiver_.unregisterSsrc(source->ssrc);
    }
}

bool MixEngine::addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                          const InputDspConfig& inputDsp, const UdpEndpoint& peerAddress) {
    releaseRetired();
    if (sourcesById_.contains(clientId)) {
        return false;
    }
    auto source = std::make_unique<Source>(config_.audio, jitterConfig, ssrc, peerAddress);
    source->dsp.setConfig(inputDsp); // a fresh chain always has free slots
    Source* receivingSource = source.get();
    if (!receiver_.registerSsrc(ssrc, [receivingSource](const RtpPacket& packet, const UdpEndpoint& sourceEndpoint) {
            receivingSource->receivePacket(packet, sourceEndpoint);
        })) {
        return false;
    }
    sourcesById_.emplace(clientId, std::move(source));
    if (!publishLayouts()) {
        receiver_.unregisterSsrc(ssrc);
        sourcesById_.erase(clientId);
        return false;
    }
    publishSnapshot();
    return true;
}

bool MixEngine::removeSource(const std::string& clientId) {
    releaseRetired();
    auto sourceIt = sourcesById_.find(clientId);
    if (sourceIt == sourcesById_.end()) {
        return false;
    }
    std::unique_ptr<Source> source = std::move(sourceIt->second);
    sourcesById_.erase(sourceIt);
    if (!publishLayouts()) {
        sourcesById_.emplace(clientId, std::move(source));
        return false;
    }
    receiver_.unregisterSsrc(source->ssrc);
    publishSnapshot();
    retire({.source = std::move(source)});
    return true;
}

bool MixEngine::addListener(const std::string& clientId, const std::optional<UdpEndpoint>& endpoint,
                            std::uint32_t serverSsrc, const OutputDspConfig& outputDsp) {
    releaseRetired();
    if (listenersById_.contains(clientId)) {
        return false;
    }
    auto listener = std::make_unique<Listener>(config_.audio, serverSsrc, config_.payloadType);
    if (endpoint) {
        listener->endpoint.store(packEndpoint(*endpoint), std::memory_order_release);
    }
    listener->output.setConfig(outputDsp); // a fresh chain always has free slots
    listenersById_.emplace(clientId, std::move(listener));
    if (!publishLayouts()) {
        listenersById_.erase(clientId);
        return false;
    }
    publishSnapshot();
    return true;
}

bool MixEngine::removeListener(const std::string& clientId) {
    releaseRetired();
    auto listenerIt = listenersById_.find(clientId);
    if (listenerIt == listenersById_.end()) {
        return false;
    }
    std::unique_ptr<Listener> listener = std::move(listenerIt->second);
    listenersById_.erase(listenerIt);
    publishSnapshot();
    retire({.listener = std::move(listener)});
    return true;
}

bool MixEngine::setListenerEndpoint(const std::string& clientId, const UdpEndpoint& endpoint) {
    releaseRetired();
    auto listenerIt = listenersById_.find(clientId);
    if (listenerIt == listenersById_.end()) {
        return false;
    }
    listenerIt->second->endpoint.store(packEndpoint(endpoint), std::memory_order_release);
    return true;
}

std::optional<UdpEndpoint> MixEngine::getSourceEndpoint(const std::string& clientId) const {
    auto sourceIt = sourcesById_.find(clientId);
    return sourceIt == sourcesById_.end() ? std::nullopt : unpackEndpoint(sourceIt->second->latestEndpoint.load(std::memory_order_acquire));
}

std::optional<std::chrono::steady_clock::time_point> MixEngine::getLastRtpTime(const std::string& clientId) const {
    const auto sourceIt = sourcesById_.find(clientId);
    if (sourceIt == sourcesById_.end()) return std::nullopt;
    const std::chrono::steady_clock::rep lastPacketTicks = sourceIt->second->lastPacketTicks.load(std::memory_order_relaxed);
    if (lastPacketTicks == 0) return std::nullopt;
    return std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(lastPacketTicks));
}

std::optional<UdpEndpoint> MixEngine::getRejectedSourceEndpoint(const std::string& clientId) const {
    auto sourceIt = sourcesById_.find(clientId);
    return sourceIt == sourcesById_.end() ? std::nullopt : unpackEndpoint(sourceIt->second->rejectedEndpoint.load(std::memory_order_relaxed));
}

std::uint64_t MixEngine::getRejectedPacketCount(const std::string& clientId) const {
    auto sourceIt = sourcesById_.find(clientId);
    return sourceIt == sourcesById_.end() ? 0 : sourceIt->second->rejectedPacketCount.load(std::memory_order_relaxed);
}

bool MixEngine::applyRouting(const Routing& routing) {
    releaseRetired();
    std::optional<Routing> previousRouting = std::move(latestRouting_);
    latestRouting_ = routing;
    if (!publishLayouts()) {
        latestRouting_ = std::move(previousRouting);
        return false;
    }
    return true;
}

bool MixEngine::updateDsp(const std::string& clientId, const InputDspConfig& inputDsp) {
    releaseRetired();
    auto sourceIt = sourcesById_.find(clientId);
    return sourceIt != sourcesById_.end() && sourceIt->second->dsp.setConfig(inputDsp);
}

bool MixEngine::updateOutputDsp(const std::string& clientId, const OutputDspConfig& outputDsp) {
    releaseRetired();
    auto listenerIt = listenersById_.find(clientId);
    return listenerIt != listenersById_.end() && listenerIt->second->output.setConfig(outputDsp);
}

void MixEngine::releaseRetired() {
    const std::uint64_t finishedTick = finishedTickCount_.load(std::memory_order_acquire);
    std::erase_if(retiredItems_, [finishedTick](const Retired& retired) { return retired.startedTick <= finishedTick; });
}

void MixEngine::tick() {
    const std::uint64_t tickNumber = startedTickCount_.load(std::memory_order_relaxed) + 1;
    startedTickCount_.store(tickNumber, std::memory_order_relaxed);
    // Pairs with the fence in getStartedTick(): either control sees this tick, or this tick sees control's changes.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const Snapshot* snapshot = snapshot_.load(std::memory_order_acquire);
    // Unheard sources are pulled too, so their inboxes never fill and their DSP updates settle.
    for (Source* source : snapshot->sources) {
        source->dsp.pull(tickNumber);
    }
    for (Listener* listener : snapshot->listeners) {
        sendMix(*listener, tickNumber);
    }
    finishedTickCount_.store(tickNumber, std::memory_order_release);
}

void MixEngine::sendMix(Listener& listener, std::uint64_t tickNumber) {
    // Pulled even when silent, so mixer and DSP updates settle.
    const std::int32_t* chunk = listener.output.pull(tickNumber);
    const std::optional<UdpEndpoint> endpoint = unpackEndpoint(listener.endpoint.load(std::memory_order_acquire));
    if (!endpoint || listener.isSilent.load(std::memory_order_acquire)) {
        listener.packetizer.skipChunk(); // time goes on while nothing is sent
        return;
    }
    if (receiver_.sendTo(*endpoint, listener.packetizer.buildAudio(chunk))) {
        listener.sentPacketCount.fetch_add(1, std::memory_order_relaxed);
    } else {
        listener.packetizer.markTalkspurtStart();
    }
}

std::uint64_t MixEngine::getSentPacketCount(const std::string& clientId) const {
    auto listenerIt = listenersById_.find(clientId);
    return listenerIt == listenersById_.end() ? 0 : listenerIt->second->sentPacketCount.load(std::memory_order_relaxed);
}

std::uint64_t MixEngine::getUnknownSsrcCount() const {
    return receiver_.getUnknownSsrcCount();
}

std::optional<JitterBuffer::Stats> MixEngine::getJitterStats(const std::string& clientId) const {
    auto sourceIt = sourcesById_.find(clientId);
    if (sourceIt == sourcesById_.end()) {
        return std::nullopt;
    }
    return sourceIt->second->jitter.getStats();
}

bool MixEngine::publishLayouts() {
    std::vector<std::pair<Listener*, std::vector<Mixer::Entry>>> changedLayouts;
    for (const auto& [listenerId, listener] : listenersById_) {
        std::vector<Mixer::Entry> nextLayout;
        if (latestRouting_) {
            for (const MixSource& mixSource : latestRouting_->getMix(listenerId)) {
                auto sourceIt = sourcesById_.find(mixSource.clientId);
                if (sourceIt != sourcesById_.end() && nextLayout.size() < Mixer::kMaxInputs) {
                    nextLayout.push_back({&sourceIt->second->dsp, mixSource.weight});
                }
            }
        }
        if (isSameLayout(nextLayout, listener->publishedLayout)) {
            continue;
        }
        if (!listener->mixer.canPublish()) {
            return false;
        }
        changedLayouts.emplace_back(listener.get(), std::move(nextLayout));
    }
    for (auto& [listener, nextLayout] : changedLayouts) {
        listener->mixer.publish(nextLayout); // valid and with a free slot, checked above
        listener->isSilent.store(nextLayout.empty(), std::memory_order_release);
        listener->publishedLayout = std::move(nextLayout);
    }
    return true;
}

void MixEngine::publishSnapshot() {
    auto nextSnapshot = std::make_unique<Snapshot>();
    for (const auto& [clientId, source] : sourcesById_) {
        nextSnapshot->sources.push_back(source.get());
    }
    for (const auto& [clientId, listener] : listenersById_) {
        nextSnapshot->listeners.push_back(listener.get());
    }
    snapshot_.store(nextSnapshot.get(), std::memory_order_release);
    std::unique_ptr<Snapshot> previousSnapshot = std::exchange(latestSnapshot_, std::move(nextSnapshot));
    if (previousSnapshot) {
        retire({.snapshot = std::move(previousSnapshot)});
    }
}

std::uint64_t MixEngine::getStartedTick() const {
    // Pairs with the fence in tick().
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return startedTickCount_.load(std::memory_order_relaxed);
}

void MixEngine::retire(Retired retired) {
    retired.startedTick = getStartedTick();
    retiredItems_.push_back(std::move(retired));
}
