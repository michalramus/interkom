#pragma once

#include "audio/AudioConfig.hpp"
#include "rtp/RTPStream.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <semaphore>
#include <thread>
#include <vector>

// Sends L16 audio over RTP from its own thread. push() is called from the mic
// callback: it copies the samples into a ring and wakes the sender thread, so
// the audio thread never touches the socket.
//
// Whatever the device hands to push(), packets carry exactly framesPerChunk
// samples, and their timestamps count samples (not wall time), so a jitter
// buffer can line them up chunk by chunk.
class RTPSender {
  public:
    RTPSender(RTPConfig config, const AudioConfig& audio, int rtPriorityOffset);
    ~RTPSender();
    RTPSender(const RTPSender&) = delete;
    RTPSender& operator=(const RTPSender&) = delete;

    bool start();
    void stop();

    // Audio thread. int32 samples saturate to L16. Any number of samples; each full chunk becomes a packet.
    // Never blocks; drops a packet if the ring is full.
    void push(const std::int32_t* samples, std::uint32_t frames);

  private:
    // 64 packets is 171 ms of 2.67 ms chunks (at the defaults): room for a device that hands
    // over a whole period at once, or a mixer catching up after a stall.
    static constexpr std::uint8_t kSlots{64};
    static_assert(kSlots > 0); // indices wrap modulo kSlots

    struct Slot {
        std::array<std::uint8_t, kMaxFrames * 2> payload{}; // big-endian L16
        static_assert(kMaxFrames * 2 <= std::numeric_limits<std::uint16_t>::max()); // run()'s bytes
        std::uint32_t timestamp = 0;
    };

    void run();

    RTPConfig config_;
    AudioConfig audio_;
    std::uint16_t chunk_ = 0; // audio_.framesPerChunk, narrowed once start() has range-checked it
    int rtPriorityOffset_;
    RTPStream rtp_;

    // Single-producer single-consumer: the audio thread writes, run() reads.
    std::vector<Slot> slots_{kSlots};
    std::atomic<std::uint8_t> read_{0}; // < kSlots
    std::atomic<std::uint8_t> write_{0};
    static_assert(std::atomic<std::uint8_t>::is_always_lock_free);
    std::counting_semaphore<kSlots> ready_{0};
    std::uint16_t filled_ = 0;    // audio thread: samples in the slot being filled, < framesPerChunk
    std::uint32_t timestamp_ = 0; // audio thread: first sample of that slot
    std::atomic_bool quit_{false};
    std::thread thread_;
};
