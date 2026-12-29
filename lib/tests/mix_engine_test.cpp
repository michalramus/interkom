// MixEngine over loopback UDP: fake clients send RTP, listeners receive their mixes.

#include "check.hpp"
#include "mix/MixEngine.hpp"
#include "mix/Routing.hpp"
#include "rtp/RtpDemuxReceiver.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* const kLoopback = "127.0.0.1";
constexpr std::uint16_t kFrames = 32;
constexpr auto kTickPeriod = std::chrono::microseconds(2667);

// An RTP packet with L16 samples in network byte order.
std::vector<std::uint8_t> buildPacket(std::uint32_t ssrc, std::uint16_t sequence, std::uint32_t timestamp,
                                      std::int16_t sampleValue) {
    std::vector<std::uint8_t> packet{0x80, 96};
    packet.push_back(static_cast<std::uint8_t>(sequence >> 8));
    packet.push_back(static_cast<std::uint8_t>(sequence));
    for (std::uint32_t word : {timestamp, ssrc}) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            packet.push_back(static_cast<std::uint8_t>(word >> shift));
        }
    }
    for (std::uint16_t frameIndex = 0; frameIndex < kFrames; ++frameIndex) {
        auto bits = static_cast<std::uint16_t>(sampleValue);
        packet.push_back(static_cast<std::uint8_t>(bits >> 8));
        packet.push_back(static_cast<std::uint8_t>(bits));
    }
    return packet;
}

// Polls until the condition holds or three seconds pass.
bool waitUntil(const std::function<bool()>& condition) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return condition();
}

// The IP sources are accepted from in these tests.
UdpEndpoint getLoopbackAddress() { return *resolveEndpoint(kLoopback, 0); }

// An RTP packet without payload.
std::vector<std::uint8_t> buildKeepalive(std::uint32_t ssrc) {
    std::vector<std::uint8_t> packet = buildPacket(ssrc, 0, 0, 0);
    packet.resize(12);
    return packet;
}

std::uint32_t getServerSsrc(std::size_t clientIndex) { return 0x5000 + static_cast<std::uint32_t>(clientIndex); }

// One client: sends a constant tone with its SSRC and records the mix it gets back.
struct FakeClient {
    std::string clientId;
    std::uint32_t ssrc = 0;
    std::int16_t sampleValue = 0;
    RtpDemuxReceiver socket{1};
    std::atomic<int> receivedCount{0};
    std::atomic<int> markedCount{0};
    std::atomic<int> lastFirstSample{0};
    std::atomic<int> lastLastSample{0};
    std::atomic<std::uint32_t> lastTimestamp{0};
    std::atomic<std::uint32_t> lastTimestampStep{0};
    std::atomic<int> receivedFrames{0};
    std::uint16_t sentSequence = 0;
};

// Three clients, an engine and a mix thread that sends every client's packet and ticks each period.
class Harness {
  public:
    Harness() : server_(16), engine_(server_, MixEngineConfig{}) {
        CHECK(server_.start(kLoopback, 0));
        auto serverEndpoint = resolveEndpoint(kLoopback, server_.getLocalPort());
        CHECK(serverEndpoint.has_value());
        serverEndpoint_ = *serverEndpoint;
        const std::array<std::int16_t, 3> sampleValues{1000, 2000, 4000};
        for (std::size_t clientIndex = 0; clientIndex < sampleValues.size(); ++clientIndex) {
            auto& client = *clients_.emplace_back(std::make_unique<FakeClient>());
            client.clientId = std::string(1, static_cast<char>('A' + clientIndex));
            client.ssrc = 0x1000 + static_cast<std::uint32_t>(clientIndex);
            client.sampleValue = sampleValues[clientIndex];
            CHECK(client.socket.start(kLoopback, 0));
            CHECK(client.socket.registerSsrc(
                getServerSsrc(clientIndex),
                [&client](const RtpPacket& packet, const UdpEndpoint&) {
                    if (packet.isTalkspurtStart) {
                        client.markedCount.fetch_add(1);
                    }
                    client.lastFirstSample.store(packet.samples[0]);
                    client.lastLastSample.store(packet.samples[packet.frames - 1]);
                    client.lastTimestampStep.store(packet.timestamp - client.lastTimestamp.load());
                    client.lastTimestamp.store(packet.timestamp);
                    client.receivedFrames.store(packet.frames);
                    client.receivedCount.fetch_add(1);
                }));
        }
    }

    ~Harness() { stopMixThread(); }

    FakeClient& getClient(std::size_t clientIndex) { return *clients_[clientIndex]; }
    MixEngine& getEngine() { return engine_; }
    RtpDemuxReceiver& getServer() { return server_; }
    const UdpEndpoint& getServerEndpoint() const { return serverEndpoint_; }

    // Adds every client as source and listener.
    void addAll() {
        for (std::size_t clientIndex = 0; clientIndex < clients_.size(); ++clientIndex) {
            FakeClient& client = *clients_[clientIndex];
            CHECK(engine_.addSource(client.clientId, client.ssrc, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
            auto clientEndpoint = resolveEndpoint(kLoopback, client.socket.getLocalPort());
            CHECK(clientEndpoint.has_value());
            CHECK(engine_.addListener(client.clientId, *clientEndpoint, getServerSsrc(clientIndex), OutputDspConfig{}));
        }
    }

    void startMixThread() {
        isRunning_.store(true);
        mixThread_ = std::thread([this] {
            auto deadline = std::chrono::steady_clock::now();
            std::uint32_t timestamp = 0;
            while (isRunning_.load()) {
                for (auto& client : clients_) {
                    CHECK(client->socket.sendTo(serverEndpoint_,
                                                buildPacket(client->ssrc, client->sentSequence++, timestamp,
                                                            client->sampleValue)));
                }
                timestamp += kFrames;
                engine_.tick();
                deadline += kTickPeriod;
                std::this_thread::sleep_until(deadline);
            }
        });
    }

    void stopMixThread() {
        isRunning_.store(false);
        if (mixThread_.joinable()) {
            mixThread_.join();
        }
    }

  private:
    RtpDemuxReceiver server_;
    MixEngine engine_;
    UdpEndpoint serverEndpoint_;
    std::vector<std::unique_ptr<FakeClient>> clients_;
    std::atomic<bool> isRunning_{false};
    std::thread mixThread_;
};

// One client's state in the one group of these tests.
struct GroupState {
    bool mute = false;
    bool deaf = false;
    int volume = 100;
};

// Everyone in one group: a listener hears every other unmuted client at its own volume, unless deaf.
Routing makeAllRouting(const std::vector<std::string>& clientIds, const std::map<std::string, GroupState>& statesById) {
    const auto getState = [&](const std::string& clientId) {
        auto stateIt = statesById.find(clientId);
        return stateIt == statesById.end() ? GroupState{} : stateIt->second;
    };
    std::map<std::string, std::vector<MixSource>> mixesByListener;
    for (const std::string& listenerId : clientIds) {
        std::vector<MixSource>& listenerMix = mixesByListener[listenerId];
        if (getState(listenerId).deaf) continue;
        for (const std::string& sourceId : clientIds) {
            if (sourceId != listenerId && !getState(sourceId).mute) {
                listenerMix.push_back({sourceId, getWeightFromVolume(getState(listenerId).volume)});
            }
        }
    }
    return Routing(mixesByListener);
}

// Everyone in one group, with optional per-client state.
Routing makeGroupRouting(const std::map<std::string, GroupState>& statesById = {}) {
    return makeAllRouting({"A", "B", "C"}, statesById);
}

// True once the client's latest mix packet holds the expected constant sample.
bool hasSteadySample(FakeClient& client, int expectedSample) {
    return waitUntil([&] {
        return client.lastFirstSample.load() == expectedSample && client.lastLastSample.load() == expectedSample;
    });
}

void eachListenerHearsTheOthersAtUnity() {
    Harness harness;
    harness.addAll();
    CHECK(harness.getEngine().applyRouting(makeGroupRouting()));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));
    CHECK(hasSteadySample(harness.getClient(1), 1000 + 4000));
    CHECK(hasSteadySample(harness.getClient(2), 1000 + 2000));
    CHECK(harness.getClient(0).receivedFrames.load() == kFrames);
    CHECK(harness.getClient(0).lastTimestampStep.load() == kFrames);
    CHECK(harness.getEngine().getSentPacketCount("A") > 0);
}

void mutedSourceIsLeftOut() {
    Harness harness;
    harness.addAll();
    CHECK(harness.getEngine().applyRouting(makeGroupRouting({{"B", GroupState{.mute = true}}})));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), 4000));
    CHECK(hasSteadySample(harness.getClient(2), 1000));
}

void halfVolumeHalvesAmplitude() {
    Harness harness;
    harness.addAll();
    CHECK(harness.getEngine().applyRouting(makeGroupRouting({{"A", GroupState{.volume = 50}}})));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), (2000 + 4000) / 2));
    CHECK(hasSteadySample(harness.getClient(1), 1000 + 4000));
}

// Deaf listeners get no packets at all, and the sources nobody hears never overflow.
void silentListenersGetNothing() {
    Harness harness;
    harness.addAll();
    const GroupState deafState{.deaf = true};
    CHECK(harness.getEngine().applyRouting(makeGroupRouting({{"A", deafState}, {"B", deafState}, {"C", deafState}})));
    harness.startMixThread();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200)); // longer than an inbox of 256 chunks
    harness.stopMixThread();
    for (std::size_t clientIndex = 0; clientIndex < 3; ++clientIndex) {
        FakeClient& client = harness.getClient(clientIndex);
        CHECK(client.receivedCount.load() == 0);
        CHECK(harness.getEngine().getSentPacketCount(client.clientId) == 0);
        std::optional<JitterBuffer::Stats> jitterStats = harness.getEngine().getJitterStats(client.clientId);
        CHECK(jitterStats.has_value());
        CHECK(jitterStats->received > 256);
        CHECK(jitterStats->dropped == 0);
    }
}

// The first packet of every audible stretch has the RTP marker, the others do not.
void markerFlagsTheFirstPacketAfterSilence() {
    Harness harness;
    harness.addAll();
    MixEngine& engine = harness.getEngine();
    CHECK(engine.applyRouting(makeGroupRouting()));
    harness.startMixThread();
    FakeClient& client = harness.getClient(0);
    CHECK(waitUntil([&] { return client.receivedCount.load() > 20; }));
    CHECK(client.markedCount.load() == 1);
    const GroupState deafState{.deaf = true};
    CHECK(waitUntil([&] { return engine.applyRouting(makeGroupRouting({{"A", deafState}})); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(waitUntil([&] { return engine.applyRouting(makeGroupRouting()); }));
    const int receivedWhileDeaf = client.receivedCount.load();
    CHECK(waitUntil([&] { return client.receivedCount.load() > receivedWhileDeaf + 20; }));
    CHECK(client.markedCount.load() == 2);
}

// Packets whose SSRC is no source are counted and dropped.
void unknownSsrcIsDropped() {
    Harness harness;
    harness.addAll();
    CHECK(harness.getEngine().applyRouting(makeGroupRouting()));
    RtpDemuxReceiver strangerSocket{1};
    CHECK(strangerSocket.start(kLoopback, 0));
    for (std::uint16_t sequence = 0; sequence < 5; ++sequence) {
        CHECK(strangerSocket.sendTo(harness.getServerEndpoint(), buildPacket(0x9999, sequence, sequence * kFrames, 8000)));
    }
    CHECK(waitUntil([&] { return harness.getEngine().getUnknownSsrcCount() == 5; }));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));
}

// Sources and listeners come and go while the mix thread runs.
void removeWhileRunning() {
    Harness harness;
    harness.addAll();
    MixEngine& engine = harness.getEngine();
    CHECK(engine.applyRouting(makeGroupRouting()));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));

    CHECK(waitUntil([&] { return engine.removeSource("B"); }));
    CHECK(!engine.removeSource("B"));
    CHECK(!engine.getJitterStats("B").has_value());
    CHECK(hasSteadySample(harness.getClient(0), 4000));
    CHECK(hasSteadySample(harness.getClient(2), 1000));

    FakeClient& clientB = harness.getClient(1);
    CHECK(waitUntil([&] { return engine.addSource("B", clientB.ssrc, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()); }));
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));

    CHECK(waitUntil([&] { return engine.removeListener("C"); }));
    CHECK(engine.getSentPacketCount("C") == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const int receivedByC = harness.getClient(2).receivedCount.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(harness.getClient(2).receivedCount.load() == receivedByC);
    CHECK(hasSteadySample(harness.getClient(1), 1000 + 4000));

    // Churn: every round frees what earlier rounds retired.
    for (int round = 0; round < 50; ++round) {
        CHECK(waitUntil([&] { return engine.removeSource("A"); }));
        CHECK(waitUntil([&] { return engine.addSource("A", harness.getClient(0).ssrc, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()); }));
    }
    CHECK(hasSteadySample(harness.getClient(1), 1000 + 4000));
}

// The output limiter and input DSP can be changed while running.
void dspUpdatesApply() {
    Harness harness;
    harness.addAll();
    MixEngine& engine = harness.getEngine();
    CHECK(engine.applyRouting(makeGroupRouting()));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));
    OutputDspConfig quietOutput;
    quietOutput.limiter.ceilingDb = -20; // about 3277
    CHECK(waitUntil([&] { return engine.updateOutputDsp("A", quietOutput); }));
    CHECK(waitUntil([&] { return std::abs(harness.getClient(0).lastFirstSample.load()) <= 3277; }));
    InputDspConfig compressedInput;
    compressedInput.compressor.enabled = true;
    compressedInput.compressor.thresholdDb = -40;
    compressedInput.compressor.ratio = 20;
    CHECK(waitUntil([&] { return engine.updateDsp("C", compressedInput); }));
    CHECK(waitUntil([&] { return harness.getClient(1).lastFirstSample.load() < 1000 + 4000 - 1000; }));
    CHECK(!engine.updateDsp("X", compressedInput));
    CHECK(!engine.updateOutputDsp("X", quietOutput));
}

// Routing of one listener "L" hearing A and B, with optional per-client state.
Routing makeListenerRouting(const std::map<std::string, GroupState>& statesById = {}) {
    return makeAllRouting({"A", "B", "L"}, statesById);
}

// A silent listener's mixer keeps advancing, so routing can change again after it went deaf.
void silentListenerCanBeRoutedAgain() {
    RtpDemuxReceiver server{8};
    CHECK(server.start(kLoopback, 0));
    MixEngine engine(server, MixEngineConfig{});
    auto listenerEndpoint = resolveEndpoint(kLoopback, 9);
    CHECK(listenerEndpoint.has_value());
    CHECK(engine.addSource("A", 1, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
    CHECK(engine.addSource("B", 2, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
    CHECK(engine.addListener("L", *listenerEndpoint, 100, OutputDspConfig{}));
    CHECK(engine.applyRouting(makeListenerRouting({{"B", GroupState{.mute = true}}})));
    for (int tickIndex = 0; tickIndex < 3; ++tickIndex) {
        engine.tick();
    }
    CHECK(engine.applyRouting(makeListenerRouting()));
    CHECK(engine.applyRouting(makeListenerRouting({{"L", GroupState{.deaf = true}}})));
    for (int tickIndex = 0; tickIndex < 100; ++tickIndex) {
        engine.tick();
    }
    CHECK(engine.applyRouting(makeListenerRouting()));
}

// DSP of an unheard source and of a silent listener can still be updated.
void dspOfSilentPartsCanBeUpdated() {
    RtpDemuxReceiver server{8};
    CHECK(server.start(kLoopback, 0));
    MixEngine engine(server, MixEngineConfig{});
    auto listenerEndpoint = resolveEndpoint(kLoopback, 9);
    CHECK(listenerEndpoint.has_value());
    CHECK(engine.addSource("A", 1, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
    CHECK(engine.addListener("L", *listenerEndpoint, 100, OutputDspConfig{}));
    CHECK(engine.applyRouting(makeListenerRouting({{"L", GroupState{.deaf = true}}})));
    OutputDspConfig outputConfig;
    InputDspConfig inputConfig;
    inputConfig.compressor.enabled = true;
    for (int round = 0; round < 6; ++round) {
        for (int tickIndex = 0; tickIndex < 5; ++tickIndex) {
            engine.tick();
        }
        outputConfig.limiter.ceilingDb = -1.0f * static_cast<float>(round + 1);
        inputConfig.compressor.thresholdDb = -10.0f * static_cast<float>(round + 1);
        CHECK(engine.updateOutputDsp("L", outputConfig));
        CHECK(engine.updateDsp("A", inputConfig));
    }
}

// A packet that could not be sent does not use up the marker.
void markerSurvivesAFailedSend() {
    RtpDemuxReceiver server{8};
    RtpDemuxReceiver listenerSocket{1};
    CHECK(listenerSocket.start(kLoopback, 0));
    std::atomic<int> receivedCount{0};
    std::atomic<int> markedCount{0};
    CHECK(listenerSocket.registerSsrc(100, [&](const RtpPacket& packet, const UdpEndpoint&) {
        markedCount.fetch_add(packet.isTalkspurtStart ? 1 : 0);
        receivedCount.fetch_add(1);
    }));
    MixEngine engine(server, MixEngineConfig{});
    auto listenerEndpoint = resolveEndpoint(kLoopback, listenerSocket.getLocalPort());
    CHECK(listenerEndpoint.has_value());
    CHECK(engine.addSource("A", 1, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
    CHECK(engine.addListener("L", *listenerEndpoint, 100, OutputDspConfig{}));
    CHECK(engine.applyRouting(makeListenerRouting()));
    for (int tickIndex = 0; tickIndex < 3; ++tickIndex) {
        engine.tick(); // the server socket is not open yet, so these sends fail
    }
    CHECK(server.start(kLoopback, 0));
    for (int tickIndex = 0; tickIndex < 3; ++tickIndex) {
        engine.tick();
    }
    CHECK(waitUntil([&] { return receivedCount.load() >= 3; }));
    CHECK(markedCount.load() == 1);
}

// A listener without endpoint gets nothing until one is set; then the mix follows the endpoint.
void listenerEndpointCanBeSetLater() {
    Harness harness;
    harness.addAll();
    MixEngine& engine = harness.getEngine();
    CHECK(engine.removeListener("A"));
    CHECK(engine.addListener("A", std::nullopt, getServerSsrc(0), OutputDspConfig{}));
    CHECK(engine.applyRouting(makeGroupRouting()));
    harness.startMixThread();
    CHECK(hasSteadySample(harness.getClient(1), 1000 + 4000));
    CHECK(harness.getClient(0).receivedCount.load() == 0);
    CHECK(engine.getSentPacketCount("A") == 0);
    auto clientEndpoint = resolveEndpoint(kLoopback, harness.getClient(0).socket.getLocalPort());
    CHECK(engine.setListenerEndpoint("A", *clientEndpoint));
    CHECK(hasSteadySample(harness.getClient(0), 2000 + 4000));
    CHECK(!engine.setListenerEndpoint("Z", *clientEndpoint));
}

// A keepalive teaches the source's endpoint without feeding audio.
void keepaliveTeachesSourceEndpoint() {
    RtpDemuxReceiver server{4};
    CHECK(server.start(kLoopback, 0));
    MixEngine engine(server, MixEngineConfig{});
    CHECK(engine.addSource("A", 1, JitterConfig{}, InputDspConfig{}, getLoopbackAddress()));
    CHECK(!engine.getSourceEndpoint("A").has_value());
    CHECK(!engine.getLastRtpTime("A").has_value());
    RtpDemuxReceiver clientSocket{1};
    CHECK(clientSocket.start(kLoopback, 0));
    const UdpEndpoint serverEndpoint = *resolveEndpoint(kLoopback, server.getLocalPort());
    const auto sendTime = std::chrono::steady_clock::now();
    CHECK(clientSocket.sendTo(serverEndpoint, buildKeepalive(1)));
    CHECK(waitUntil([&] { return engine.getSourceEndpoint("A").has_value(); }));
    CHECK(engine.getLastRtpTime("A") >= sendTime);
    CHECK(engine.getLastRtpTime("A") <= std::chrono::steady_clock::now());
    CHECK(getEndpointPort(*engine.getSourceEndpoint("A")) == clientSocket.getLocalPort());
    engine.tick();
    CHECK(engine.getJitterStats("A")->received == 0);
    CHECK(clientSocket.sendTo(serverEndpoint, buildPacket(1, 0, 0, 100)));
    CHECK(waitUntil([&] {
        engine.tick();
        return engine.getJitterStats("A")->received == 1;
    }));
    CHECK(engine.getRejectedPacketCount("A") == 0);
}

// Packets from an IP other than the client's control connection are dropped and counted.
void otherSourceIpIsRejected() {
    RtpDemuxReceiver server{4};
    CHECK(server.start(kLoopback, 0));
    MixEngine engine(server, MixEngineConfig{});
    CHECK(engine.addSource("A", 1, JitterConfig{}, InputDspConfig{}, *resolveEndpoint("10.9.9.9", 0)));
    RtpDemuxReceiver clientSocket{1};
    CHECK(clientSocket.start(kLoopback, 0));
    const UdpEndpoint serverEndpoint = *resolveEndpoint(kLoopback, server.getLocalPort());
    CHECK(clientSocket.sendTo(serverEndpoint, buildPacket(1, 0, 0, 100)));
    CHECK(clientSocket.sendTo(serverEndpoint, buildKeepalive(1)));
    CHECK(waitUntil([&] { return engine.getRejectedPacketCount("A") == 2; }));
    CHECK(!engine.getSourceEndpoint("A").has_value());
    CHECK(!engine.getLastRtpTime("A").has_value());
    engine.tick();
    CHECK(engine.getJitterStats("A")->received == 0);
}

} // namespace

int main() {
    listenerEndpointCanBeSetLater();
    keepaliveTeachesSourceEndpoint();
    otherSourceIpIsRejected();
    eachListenerHearsTheOthersAtUnity();
    mutedSourceIsLeftOut();
    halfVolumeHalvesAmplitude();
    silentListenersGetNothing();
    markerFlagsTheFirstPacketAfterSilence();
    markerSurvivesAFailedSend();
    unknownSsrcIsDropped();
    removeWhileRunning();
    dspUpdatesApply();
    silentListenerCanBeRoutedAgain();
    dspOfSilentPartsCanBeUpdated();
    std::cout << "mix_engine: all passed\n";
    return 0;
}
