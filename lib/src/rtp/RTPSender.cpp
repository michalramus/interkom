#include "rtp/RTPSender.hpp"

#include "audio/AudioConfig.hpp"
#include "Clock.hpp"
#include "Converters.hpp"
#include "rtp/RTPStream.hpp"
#include "ThreadPriority.hpp"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <thread>
#include <utility>
#include <uvgrtp/lib.hh>

RTPSender::RTPSender(RTPConfig config, const AudioConfig& audio, int rtPriorityOffset)
    : config_(std::move(config)), audio_(audio), rtPriorityOffset_(rtPriorityOffset) {}

RTPSender::~RTPSender() {
    stop();
}

bool RTPSender::start() {
    // Slot::payload holds kMaxFrames samples: refuse a config that skipped validate().
    if (audio_.framesPerChunk == 0 || audio_.framesPerChunk > kMaxFrames) {
        std::cerr << "framesPerChunk out of range\n";
        return false;
    }
    chunk_ = narrowed<std::uint16_t>(audio_.framesPerChunk); // <= kMaxFrames, checked above

    if (!rtp_.open(config_, RCE_SEND_ONLY, audio_.sampleRate)) {
        return false;
    }

    quit_.store(false, std::memory_order_relaxed);
    thread_ = std::thread(&RTPSender::run, this);
    return true;
}

void RTPSender::stop() {
    if (thread_.joinable()) {
        quit_.store(true, std::memory_order_relaxed);
        ready_.release(); // wake run() so it sees quit_
        thread_.join();
    }
    rtp_.close();
}

void RTPSender::push(const std::int32_t* samples, std::uint32_t frames) {
    const std::uint16_t chunk = chunk_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        // L16 is big-endian on the wire.
        Slot& slot = slots_[write_.load(std::memory_order_relaxed)];
        writeL16BigEndian(samples[i], &slot.payload[filled_ * 2]);
        if (++filled_ < chunk) {
            continue;
        }

        slot.timestamp = timestamp_;
        timestamp_ += chunk;
        filled_ = 0;
        const std::uint8_t w = write_.load(std::memory_order_relaxed);
        const auto next = static_cast<std::uint8_t>((w + 1) % kSlots);
        if (next == read_.load(std::memory_order_acquire)) {
            continue; // ring full: this packet is lost, the slot is refilled
        }
        write_.store(next, std::memory_order_release);
        ready_.release();
    }
}

void RTPSender::run() {
    raiseThreadPriority(rtPriorityOffset_, getChunkPeriodNs(audio_));
    // chunk_ <= kMaxFrames (checked in start()), so this fits (static_assert in Slot).
    const auto bytes = static_cast<std::uint16_t>(chunk_ * 2);
    while (true) {
        ready_.acquire();
        if (quit_.load(std::memory_order_relaxed)) {
            return;
        }
        const std::uint8_t r = read_.load(std::memory_order_relaxed);
        Slot& slot = slots_[r];
        if (rtp_.stream->push_frame(slot.payload.data(), bytes, slot.timestamp, RTP_NO_FLAGS) !=
            RTP_OK) {
            std::cerr << "push_frame failed\n";
        }
        read_.store(static_cast<std::uint8_t>((r + 1) % kSlots), std::memory_order_release);
    }
}
