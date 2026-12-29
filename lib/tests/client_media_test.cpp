// The client's media path over loopback with a fake audio device: gain, mute and keepalives,
// volume, the alarm tone and reconfiguring while running.

#include "check.hpp"
#include "client/AudioDevice.hpp"
#include "client/ClientMedia.hpp"
#include "rtp/RtpDemuxReceiver.hpp"
#include "rtp/RtpPacketizer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

const char* const kLoopback = "127.0.0.1";
constexpr std::uint32_t kClientSsrc = 4242;

bool waitUntil(const std::function<bool()>& condition) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return condition();
}

// A sound card the test drives by hand: the test thread plays both audio threads.
class FakeAudioDevice : public AudioDevice {
  public:
    bool start(const AudioConfig& audio, CaptureCallback capture,
               PlaybackSource playback) override {
        startedAudio = audio;
        capture_ = std::move(capture);
        playback_ = std::move(playback);
        ++startCount;
        return true;
    }

    void stop() override {
        capture_ = nullptr;
        playback_ = nullptr;
    }

    bool isRunning() const {
        return capture_ != nullptr;
    }

    void captureSamples(const std::vector<std::int32_t>& samples) {
        capture_(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }

    std::vector<std::int32_t> playChunk() {
        const std::int32_t* chunk = playback_();
        return {chunk, chunk + startedAudio.framesPerChunk};
    }

    AudioConfig startedAudio;
    int startCount = 0;

  private:
    CaptureCallback capture_;
    PlaybackSource playback_;
};

// One packet the fake server got from the client.
struct ReceivedPacket {
    std::uint16_t frames = 0;
    std::int16_t firstSample = 0;
    bool isTalkspurtStart = false;
    std::uint16_t sourcePort = 0;
    std::uint32_t timestamp = 0;
};

// The server end: receives the client's SSRC and sends a mix back.
class FakeServer {
  public:
    FakeServer() : receiver_(1) {
        CHECK(receiver_.start(kLoopback, 0));
        CHECK(receiver_.registerSsrc(
            kClientSsrc, [this](std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                                bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint) {
                std::lock_guard lock(mutex_);
                packets_.push_back({frames, frames > 0 ? samples[0] : std::int16_t{0},
                                    isTalkspurtStart, RtpDemuxReceiver::getPort(sourceEndpoint),
                                    timestamp});
            }));
    }

    std::uint16_t getPort() const {
        return receiver_.getLocalPort();
    }

    std::vector<ReceivedPacket> getPackets() {
        std::lock_guard lock(mutex_);
        return packets_;
    }

    std::size_t countPackets(bool isAudio) {
        std::lock_guard lock(mutex_);
        return static_cast<std::size_t>(
            std::count_if(packets_.begin(), packets_.end(), [isAudio](const auto& packet) {
                return (packet.frames > 0) == isAudio;
            }));
    }

    void clearPackets() {
        std::lock_guard lock(mutex_);
        packets_.clear();
    }

    void sendMix(std::uint16_t clientPort, RtpPacketizer& packetizer, std::int32_t sampleValue,
                 std::uint16_t frames) {
        const std::vector<std::int32_t> samples(frames, sampleValue);
        CHECK(receiver_.sendTo(*RtpDemuxReceiver::resolveEndpoint(kLoopback, clientPort),
                               packetizer.buildAudio(samples.data())));
    }

  private:
    std::mutex mutex_;
    std::vector<ReceivedPacket> packets_;
    RtpDemuxReceiver receiver_; // last, so its thread stops before the rest goes
};

ClientMediaConfig makeConfig() {
    ClientMediaConfig config;
    config.keepaliveInterval = 40ms;
    return config;
}

ClientMediaEndpoints makeEndpoints(const FakeServer& server) {
    return {.localAddress = kLoopback,
            .localPort = 0,
            .serverAddress = kLoopback,
            .serverRtpPort = server.getPort(),
            .ssrc = kClientSsrc};
}

void sendsKeepaliveRightAfterStart() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    CHECK(media.isRunning() && device.isRunning());
    CHECK(waitUntil([&] { return server.countPackets(false) >= 1; }));
    CHECK(server.getPackets()[0].sourcePort == media.getLocalPort());
    media.stop();
    CHECK(!media.isRunning() && !device.isRunning());
}

void micChunksGoOutWithGain() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    media.setGain(50);
    device.captureSamples(std::vector<std::int32_t>(20, 1000)); // slices need not match the chunk
    device.captureSamples(std::vector<std::int32_t>(12, 1000));
    CHECK(waitUntil([&] { return server.countPackets(true) == 1; }));
    for (const ReceivedPacket& packet : server.getPackets()) {
        if (packet.frames > 0) {
            CHECK(packet.frames == 32);
            CHECK(packet.firstSample == 500);
            CHECK(packet.isTalkspurtStart);
            CHECK(packet.sourcePort == media.getLocalPort());
        }
    }
}

void mutedSendsOnlyKeepalives() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    media.setMuted(true);
    CHECK(media.start(makeEndpoints(server)));
    const auto mutedUntil = std::chrono::steady_clock::now() + 200ms;
    while (std::chrono::steady_clock::now() < mutedUntil) {
        device.captureSamples(std::vector<std::int32_t>(32, 1000));
        std::this_thread::sleep_for(3ms);
    }
    CHECK(server.countPackets(true) == 0);
    const std::size_t keepaliveCount = server.countPackets(false);
    CHECK(keepaliveCount >= 3 && keepaliveCount <= 7);

    media.setMuted(false);
    device.captureSamples(std::vector<std::int32_t>(32, 1000));
    CHECK(waitUntil([&] { return server.countPackets(true) == 1; }));
    CHECK(server.getPackets().back().isTalkspurtStart);
}

// Plays chunks, one per millisecond, until one is entirely sampleValue; false after two seconds.
bool playsChunkOf(FakeAudioDevice& device, std::int32_t sampleValue) {
    return waitUntil([&] {
        const std::vector<std::int32_t> chunk = device.playChunk();
        return std::all_of(chunk.begin(), chunk.end(),
                           [sampleValue](std::int32_t sample) { return sample == sampleValue; });
    });
}

void receivedMixPlaysWithVolume() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    media.setVolume(50);
    RtpPacketizer mixPacketizer{900, 96, 32};
    for (int packetIndex = 0; packetIndex < 20; ++packetIndex) {
        server.sendMix(media.getLocalPort(), mixPacketizer, 1000, 32);
    }
    CHECK(playsChunkOf(device, 500));
    media.setVolume(200);
    for (int packetIndex = 0; packetIndex < 20; ++packetIndex) {
        server.sendMix(media.getLocalPort(), mixPacketizer, 20000, 32);
    }
    CHECK(playsChunkOf(device, 40000)); // the speaker clamps to L16 itself
    CHECK(media.getJitterStats().received >= 20);
}

bool isSilent(const std::vector<std::int32_t>& chunk) {
    return std::all_of(chunk.begin(), chunk.end(), [](std::int32_t sample) { return sample == 0; });
}

void alarmPlaysForItsDurationThenStops() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    CHECK(isSilent(device.playChunk()));
    media.playAlarm(100ms); // 1200 frames at 12 kHz: 37.5 chunks of 32
    int audibleChunkCount = 0;
    for (int chunkIndex = 0; chunkIndex < 60; ++chunkIndex) {
        audibleChunkCount += isSilent(device.playChunk()) ? 0 : 1;
    }
    CHECK(audibleChunkCount == 38);

    media.playAlarm(1000ms);
    CHECK(!isSilent(device.playChunk()));
    media.playAlarm(0ms);
    device.playChunk(); // the fade-out of 5 ms
    device.playChunk();
    CHECK(isSilent(device.playChunk()));
}

// Plays chunks until frameCount samples are collected.
std::vector<std::int32_t> playsSamples(FakeAudioDevice& device, std::size_t frameCount) {
    std::vector<std::int32_t> samples;
    while (samples.size() < frameCount) {
        const std::vector<std::int32_t> chunk = device.playChunk();
        samples.insert(samples.end(), chunk.begin(), chunk.end());
    }
    return samples;
}

void alarmFadesInAndOut() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    constexpr int kFadeFrames = 60; // 5 ms at 12 kHz
    constexpr int kAlarmFrames = 1200;
    constexpr double kAmplitude = 8000;
    for (int alarmIndex = 0; alarmIndex < 2; ++alarmIndex) {
        media.playAlarm(100ms);
        const std::vector<std::int32_t> samples = playsSamples(device, 1216);
        for (int frameIndex = 0; frameIndex < kFadeFrames; ++frameIndex) {
            CHECK(std::abs(samples[frameIndex]) <= kAmplitude * (frameIndex + 1) / kFadeFrames + 1);
        }
        for (int frameIndex = kAlarmFrames - kFadeFrames; frameIndex < kAlarmFrames; ++frameIndex) {
            CHECK(std::abs(samples[frameIndex]) <=
                  kAmplitude * (kAlarmFrames - 1 - frameIndex) / kFadeFrames + 1);
        }
        CHECK(std::any_of(samples.begin() + 100, samples.begin() + 1000,
                          [](std::int32_t sample) { return std::abs(sample) > 7000; }));
        CHECK(std::all_of(samples.begin() + kAlarmFrames, samples.end(),
                          [](std::int32_t sample) { return sample == 0; }));
    }
}

void alarmToneChangesPitch() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    media.playAlarm(2000ms);
    // Rising zero crossings per 0.25 s span tell the pitch apart.
    std::vector<int> crossingCounts;
    std::int32_t previousSample = 0;
    int crossingCount = 0;
    for (int chunkIndex = 0; chunkIndex < 375; ++chunkIndex) { // 1 s
        for (std::int32_t sample : device.playChunk()) {
            crossingCount += previousSample < 0 && sample >= 0 ? 1 : 0;
            previousSample = sample;
        }
        if ((chunkIndex + 1) % 94 == 0) {
            crossingCounts.push_back(crossingCount);
            crossingCount = 0;
        }
    }
    CHECK(crossingCounts.size() == 3);
    CHECK(crossingCounts[0] != crossingCounts[1]);
    CHECK(std::abs(crossingCounts[0] - crossingCounts[2]) <= 2);
}

void fullSenderRingKeepsTimestampsOnSampleClock() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    constexpr int kRingChunks = 64;
    constexpr int kDroppedChunks = 10;
    media.setSenderPaused(true);
    for (int chunkIndex = 0; chunkIndex < kRingChunks + kDroppedChunks; ++chunkIndex) {
        device.captureSamples(std::vector<std::int32_t>(32, 1000));
    }
    CHECK(media.getDroppedChunkCount() == kDroppedChunks);
    media.setSenderPaused(false);
    CHECK(waitUntil([&] { return server.countPackets(true) == kRingChunks; }));
    std::this_thread::sleep_for(50ms);
    device.captureSamples(std::vector<std::int32_t>(32, 1000));
    CHECK(waitUntil([&] { return server.countPackets(true) == kRingChunks + 1; }));
    std::vector<ReceivedPacket> audioPackets;
    for (const ReceivedPacket& packet : server.getPackets()) {
        if (packet.frames > 0) {
            audioPackets.push_back(packet);
        }
    }
    CHECK(audioPackets[kRingChunks - 1].timestamp == (kRingChunks - 1) * 32);
    CHECK(!audioPackets[kRingChunks - 1].isTalkspurtStart);
    CHECK(audioPackets[kRingChunks].timestamp == (kRingChunks + kDroppedChunks) * 32);
    CHECK(audioPackets[kRingChunks].isTalkspurtStart);
}

void reconfigureRestartsOnSamePort() {
    FakeServer server;
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    CHECK(media.start(makeEndpoints(server)));
    const std::uint16_t localPort = media.getLocalPort();
    AudioConfig widerAudio;
    widerAudio.framesPerChunk = 64;
    JitterConfig jitter;
    jitter.startLevel = 0;
    CHECK(media.reconfigure(widerAudio, jitter));
    CHECK(device.startCount == 2 && device.startedAudio.framesPerChunk == 64);
    CHECK(media.getLocalPort() == localPort);

    server.clearPackets();
    device.captureSamples(std::vector<std::int32_t>(64, 300));
    CHECK(waitUntil([&] { return server.countPackets(true) == 1; }));
    CHECK(waitUntil([&] { return server.countPackets(false) >= 1; })); // keepalive after restart

    RtpPacketizer mixPacketizer{900, 96, 64};
    for (int packetIndex = 0; packetIndex < 10; ++packetIndex) {
        server.sendMix(localPort, mixPacketizer, 700, 64);
    }
    CHECK(playsChunkOf(device, 700));
}

void stoppedReconfigureOnlyStores() {
    FakeAudioDevice device;
    ClientMedia media{device, makeConfig()};
    AudioConfig widerAudio;
    widerAudio.framesPerChunk = 64;
    CHECK(media.reconfigure(widerAudio, JitterConfig{}));
    CHECK(device.startCount == 0 && !media.isRunning());
    FakeServer server;
    CHECK(media.start(makeEndpoints(server)));
    CHECK(device.startedAudio.framesPerChunk == 64);
}

} // namespace

int main() {
    sendsKeepaliveRightAfterStart();
    micChunksGoOutWithGain();
    mutedSendsOnlyKeepalives();
    receivedMixPlaysWithVolume();
    alarmPlaysForItsDurationThenStops();
    alarmFadesInAndOut();
    alarmToneChangesPitch();
    fullSenderRingKeepsTimestampsOnSampleClock();
    reconfigureRestartsOnSamePort();
    stoppedReconfigureOnlyStores();
    std::cout << "client_media: all tests passed\n";
    return 0;
}
