#include "client/ClientMedia.hpp"

#include "Converters.hpp"
#include "ThreadPriority.hpp"
#include "client/WakeSignal.hpp"
#include "rtp/ClientRtpSocket.hpp"
#include "rtp/RtpPacketizer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <thread>
#include <vector>

namespace {

// How many chunks the capture thread can queue for the sender.
constexpr std::uint32_t kSenderSlots{64};
constexpr std::uint32_t kMaxPercent{200};
constexpr std::int32_t kAlarmAmplitude{8000};
constexpr double kAlarmLowHz{880.0};
constexpr double kAlarmHighHz{1320.0};
constexpr std::uint32_t kAlarmToneMs{250}; // how long each of the two pitches lasts
constexpr std::uint32_t kAlarmFadeMs{5};

std::int32_t scaleByPercent(std::int32_t sample, std::uint32_t percent) {
    return toInt32(std::int64_t{sample} * percent / 100);
}

} // namespace

// Everything that lives while the media runs: socket, jitter buffer, sender thread and the audio
// callbacks' state.
struct ClientMedia::Streams {
    Streams(const ClientMediaConfig& mediaConfig, std::uint32_t ssrc, Controls& mediaControls)
        : config(mediaConfig), controls(mediaControls),
          framesPerChunk(narrowed<std::uint16_t>(mediaConfig.audio.framesPerChunk)),
          jitter(mediaConfig.audio, mediaConfig.jitter),
          packetizer(ssrc, mediaConfig.payloadType, framesPerChunk),
          socket([this](std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                        bool isTalkspurtStart) {
              if (frames > 0) {
                  jitter.add(timestamp, samples, frames, isTalkspurtStart);
              }
          }),
          senderSlots(kSenderSlots) {}

    ~Streams() {
        stopSender();
    }

    std::uint32_t getChunkPeriodNs() const {
        return static_cast<std::uint32_t>(std::uint64_t{1'000'000'000} * framesPerChunk /
                                          config.audio.sampleRate);
    }

    void startSender() {
        senderThread = std::thread([this] { runSender(); });
    }

    void stopSender() {
        if (!senderThread.joinable()) {
            return;
        }
        isStopping.store(true, std::memory_order_relaxed);
        readySignal.signal();
        senderThread.join();
    }

    // Capture thread. Cuts the device's slices into chunks with the gain applied and hands them to
    // the sender.
    void capture(const std::int32_t* samples, std::uint32_t frames) {
        const std::uint32_t gainPercent = controls.gainPercent.load(std::memory_order_relaxed);
        for (std::uint32_t frameIndex = 0; frameIndex < frames; ++frameIndex) {
            captureChunk[capturedFrames++] = scaleByPercent(samples[frameIndex], gainPercent);
            if (capturedFrames == framesPerChunk) {
                pushChunk();
                capturedFrames = 0;
            }
        }
    }

    // Capture thread. Drops the chunk if the sender is that far behind; the next queued chunk
    // tells the sender how many were dropped before it.
    void pushChunk() {
        const std::uint32_t writeIndex = writeCount.load(std::memory_order_relaxed);
        if (writeIndex - readCount.load(std::memory_order_acquire) >= kSenderSlots) {
            ++chunksDroppedSincePush;
            droppedChunkCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        SenderSlot& slot = senderSlots[writeIndex % kSenderSlots];
        slot.droppedBefore = chunksDroppedSincePush;
        chunksDroppedSincePush = 0;
        slot.isMuted = controls.isMuted.load(std::memory_order_relaxed);
        if (!slot.isMuted) {
            std::copy_n(captureChunk.begin(), framesPerChunk, slot.samples.begin());
        }
        writeCount.store(writeIndex + 1, std::memory_order_release);
        readySignal.signal();
    }

    // Playback thread. One chunk of the mix at the volume, with the alarm on top.
    const std::int32_t* play() {
        const std::int32_t* mixChunk = jitter.pull(playbackTick++);
        const std::uint32_t volumePercent = controls.volumePercent.load(std::memory_order_relaxed);
        for (std::uint16_t frameIndex = 0; frameIndex < framesPerChunk; ++frameIndex) {
            playbackChunk[frameIndex] = scaleByPercent(mixChunk[frameIndex], volumePercent);
        }
        addAlarm();
        return playbackChunk.data();
    }

    // Playback thread. Adds the two-tone alarm with a short fade at both ends; the volume does not
    // apply to it.
    void addAlarm() {
        std::uint64_t remainingFrames =
            controls.alarmRemainingFrames.load(std::memory_order_relaxed);
        const std::uint64_t startRemainingFrames = remainingFrames;
        const auto toneFrames = std::max<std::uint64_t>(
            std::uint64_t{config.audio.sampleRate} * kAlarmToneMs / 1000, 1);
        const auto fadeFrames = std::max<std::uint64_t>(
            std::uint64_t{config.audio.sampleRate} * kAlarmFadeMs / 1000, 1);
        const double gainStep = 1.0 / static_cast<double>(fadeFrames);
        for (std::uint16_t frameIndex = 0; frameIndex < framesPerChunk; ++frameIndex) {
            const double targetGain = remainingFrames > fadeFrames ? 1.0 : 0.0;
            if (targetGain == 0.0 && alarmGain == 0.0) {
                alarmPhase = 0.0;
                alarmPlayedFrames = 0;
                continue;
            }
            alarmGain = targetGain > alarmGain ? std::min(alarmGain + gainStep, 1.0)
                                               : std::max(alarmGain - gainStep, 0.0);
            const bool isHighTone = (alarmPlayedFrames / toneFrames) % 2 == 1;
            const double toneHz = isHighTone ? kAlarmHighHz : kAlarmLowHz;
            alarmPhase += 2.0 * std::numbers::pi * toneHz / config.audio.sampleRate;
            alarmPhase = std::fmod(alarmPhase, 2.0 * std::numbers::pi);
            const auto toneSample =
                static_cast<std::int32_t>(alarmGain * kAlarmAmplitude * std::sin(alarmPhase));
            playbackChunk[frameIndex] =
                toInt32(std::int64_t{playbackChunk[frameIndex]} + toneSample);
            ++alarmPlayedFrames;
            remainingFrames -= remainingFrames > 0 ? 1 : 0;
        }
        // A new playAlarm() in between wins over this countdown.
        std::uint64_t expectedRemainingFrames = startRemainingFrames;
        controls.alarmRemainingFrames.compare_exchange_strong(
            expectedRemainingFrames, remainingFrames, std::memory_order_relaxed);
    }

    // Sender thread. Sends each chunk, or a keepalive whenever no packet went out for
    // keepaliveInterval.
    void runSender() {
        raiseThreadPriority(config.rtPriorityOffset, getChunkPeriodNs());
        socket.send(packetizer.buildKeepalive());
        auto lastPacketTime = std::chrono::steady_clock::now();
        while (true) {
            const bool hasChunk =
                readySignal.waitUntil(lastPacketTime + config.keepaliveInterval);
            while (isSenderPaused.load(std::memory_order_relaxed) &&
                   !isStopping.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (isStopping.load(std::memory_order_relaxed)) {
                return;
            }
            if (hasChunk) {
                sendChunk(lastPacketTime);
            }
            if (std::chrono::steady_clock::now() - lastPacketTime >= config.keepaliveInterval) {
                socket.send(packetizer.buildKeepalive());
                lastPacketTime = std::chrono::steady_clock::now();
            }
        }
    }

    // Sender thread. A muted or dropped chunk only moves the timestamp on.
    void sendChunk(std::chrono::steady_clock::time_point& lastPacketTime) {
        const std::uint32_t readIndex = readCount.load(std::memory_order_relaxed);
        const SenderSlot& slot = senderSlots[readIndex % kSenderSlots];
        for (std::uint32_t droppedIndex = 0; droppedIndex < slot.droppedBefore; ++droppedIndex) {
            packetizer.skipChunk();
        }
        if (slot.isMuted) {
            packetizer.skipChunk();
        } else if (socket.send(packetizer.buildAudio(slot.samples.data()))) {
            lastPacketTime = std::chrono::steady_clock::now();
        } else {
            packetizer.markTalkspurtStart();
        }
        readCount.store(readIndex + 1, std::memory_order_release);
    }

    struct SenderSlot {
        std::array<std::int32_t, kMaxFrames> samples{};
        bool isMuted = false;
        std::uint32_t droppedBefore = 0; // chunks dropped just before this one
    };

    const ClientMediaConfig config;
    Controls& controls;
    const std::uint16_t framesPerChunk;
    JitterBuffer jitter;
    RtpPacketizer packetizer; // sender thread
    ClientRtpSocket socket;

    // Single producer, single consumer: the capture thread writes, the sender thread reads.
    std::vector<SenderSlot> senderSlots;
    std::atomic<std::uint32_t> writeCount{0};
    std::atomic<std::uint32_t> readCount{0};
    WakeSignal readySignal; // one signal per queued chunk, and one for stopping
    std::atomic<bool> isStopping{false};
    std::atomic<bool> isSenderPaused{false};
    std::atomic<std::uint64_t> droppedChunkCount{0};
    std::thread senderThread;

    // Capture thread only.
    std::array<std::int32_t, kMaxFrames> captureChunk{};
    std::uint16_t capturedFrames = 0;
    std::uint32_t chunksDroppedSincePush = 0;

    // Playback thread only.
    std::array<std::int32_t, kMaxFrames> playbackChunk{};
    std::uint64_t playbackTick = 0;
    double alarmPhase = 0.0;
    double alarmGain = 0.0; // 0 silent, 1 full tone
    std::uint64_t alarmPlayedFrames = 0;
};

ClientMedia::ClientMedia(AudioDevice& device, const ClientMediaConfig& config)
    : device_(device), config_(config) {}

ClientMedia::~ClientMedia() {
    stop();
}

bool ClientMedia::start(const ClientMediaEndpoints& endpoints) {
    stop();
    auto streams = std::make_unique<Streams>(config_, endpoints.ssrc, controls_);
    RtpDemuxConfig socketConfig;
    socketConfig.rtPriorityOffset = config_.rtPriorityOffset;
    socketConfig.chunkPeriodNs = streams->getChunkPeriodNs();
    if (!streams->socket.start(endpoints.localAddress, endpoints.localPort, endpoints.serverAddress,
                               endpoints.serverRtpPort, socketConfig)) {
        return false;
    }
    Streams* runningStreams = streams.get();
    if (!device_.start(
            config_.audio,
            [runningStreams](const std::int32_t* samples, std::uint32_t frames) {
                runningStreams->capture(samples, frames);
            },
            [runningStreams] { return runningStreams->play(); })) {
        return false;
    }
    streams->startSender();
    endpoints_ = endpoints;
    streams_ = std::move(streams);
    return true;
}

void ClientMedia::stop() {
    if (!streams_) {
        return;
    }
    // Stop the producers before what they feed.
    device_.stop();
    streams_->stopSender();
    streams_->socket.stop();
    streams_.reset();
}

std::uint16_t ClientMedia::getLocalPort() const {
    return streams_ ? streams_->socket.getLocalPort() : 0;
}

void ClientMedia::setMuted(bool isMuted) {
    controls_.isMuted.store(isMuted, std::memory_order_relaxed);
}

void ClientMedia::setVolume(std::uint32_t volumePercent) {
    controls_.volumePercent.store(std::min(volumePercent, kMaxPercent), std::memory_order_relaxed);
}

void ClientMedia::setGain(std::uint32_t gainPercent) {
    controls_.gainPercent.store(std::min(gainPercent, kMaxPercent), std::memory_order_relaxed);
}

void ClientMedia::playAlarm(std::chrono::milliseconds duration) {
    const auto durationMs = static_cast<std::uint64_t>(std::max<std::int64_t>(duration.count(), 0));
    controls_.alarmRemainingFrames.store(durationMs * config_.audio.sampleRate / 1000,
                                         std::memory_order_relaxed);
}

bool ClientMedia::reconfigure(const AudioConfig& audio, const JitterConfig& jitter) {
    config_.audio = audio;
    config_.jitter = jitter;
    if (!streams_) {
        return true;
    }
    ClientMediaEndpoints restartEndpoints = endpoints_;
    restartEndpoints.localPort = getLocalPort(); // the server may be sending to this port
    stop();
    return start(restartEndpoints);
}

std::uint64_t ClientMedia::getDroppedChunkCount() const {
    return streams_ ? streams_->droppedChunkCount.load(std::memory_order_relaxed) : 0;
}

void ClientMedia::setSenderPaused(bool isPaused) {
    if (streams_) {
        streams_->isSenderPaused.store(isPaused, std::memory_order_relaxed);
    }
}

JitterBuffer::Stats ClientMedia::getJitterStats() const {
    return streams_ ? streams_->jitter.getStats() : JitterBuffer::Stats{};
}
