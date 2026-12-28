#pragma once

#include "rtp/RTPStream.hpp"

#include <cstdint>
#include <functional>
#include <memory>

// Receives L16 audio over RTP. uvgRTP runs its own receive thread and calls
// the callback the moment a packet lands, already decoded to host-order
// samples; the callback feeds a jitter buffer and must not block.
class RTPReceiver {
  public:
    // samples are valid only for the duration of the call.
    // isTalkspurtStart is the RTP marker bit: the sender was silent before this packet.
    using Callback = std::function<void(std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                                        bool isTalkspurtStart)>;

    RTPReceiver(RTPConfig config, std::uint32_t sampleRate, Callback callback);
    ~RTPReceiver();
    RTPReceiver(const RTPReceiver&) = delete;
    RTPReceiver& operator=(const RTPReceiver&) = delete;

    bool start();
    void stop();

    struct Hook; // decode state; public so uvgRTP's hook can reach it

  private:
    RTPConfig config_;
    std::uint32_t sampleRate_;
    std::unique_ptr<Hook> hook_;
    RTPStream rtp_;
};
