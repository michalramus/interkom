#include "rtp/RTPReceiver.hpp"

#include "rtp/RTPStream.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <utility>
#include <uvgrtp/lib.hh>

struct RTPReceiver::Hook {
    Callback callback;
    static constexpr std::uint16_t kMaxSamples{4096}; // on_frame's frames fit uint16
    static_assert(kMaxSamples > 0);
    std::array<std::int16_t, kMaxSamples> samples{};   // uvgRTP receive thread only
};

namespace {

// Runs on uvgRTP's receive thread. L16 is big-endian on the wire.
void on_frame(void* arg, uvgrtp::frame::rtp_frame* frame) {
    auto* hook = static_cast<RTPReceiver::Hook*>(arg);
    // payload_len is uvgRTP's size_t; capped at the 4096-sample scratch first.
    const auto frames =
        static_cast<std::uint16_t>(std::min(frame->payload_len / 2, hook->samples.size()));
    for (std::uint16_t i = 0; i < frames; ++i) {
        hook->samples[i] =
            static_cast<std::int16_t>(frame->payload[i * 2] << 8 | frame->payload[i * 2 + 1]);
    }
    hook->callback(frame->header.timestamp, hook->samples.data(), frames, frame->header.marker != 0);
    uvgrtp::frame::dealloc_frame(frame);
}

} // namespace

RTPReceiver::RTPReceiver(RTPConfig config, std::uint32_t sampleRate, Callback callback)
    : config_(std::move(config)), sampleRate_(sampleRate), hook_(std::make_unique<Hook>()) {
    hook_->callback = std::move(callback);
}

RTPReceiver::~RTPReceiver() {
    stop();
}

bool RTPReceiver::start() {
    if (!rtp_.open(config_, RCE_RECEIVE_ONLY, sampleRate_)) {
        return false;
    }
    if (rtp_.stream->install_receive_hook(hook_.get(), on_frame) != RTP_OK) {
        std::cerr << "install_receive_hook failed\n";
        return false;
    }
    return true;
}

void RTPReceiver::stop() {
    // Closing stops and joins uvgRTP's receive thread, so the hook cannot fire
    // after this returns.
    rtp_.close();
}
