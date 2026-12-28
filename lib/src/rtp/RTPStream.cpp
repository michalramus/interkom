#include "rtp/RTPStream.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <uvgrtp/lib.hh>

RTPStream::RTPStream() = default;
RTPStream::~RTPStream() { close(); }

bool RTPStream::open(const RTPConfig& config, int flags, std::uint32_t sampleRate) {
    context = std::make_unique<uvgrtp::context>();
    session = context->create_session(config.address);
    if (session == nullptr) {
        std::cerr << "create_session failed\n";
        return false;
    }
    stream = session->create_stream(config.port, RTP_FORMAT_L16_MONO, flags);
    if (stream == nullptr) {
        std::cerr << "create_stream failed\n";
        return false;
    }
    // L16_MONO is RFC 3551 payload type 11, which fixes the clock at 44.1 kHz.
    //So override the clock with the real sample rate
    // sampleRate <= kMaxSampleRate (192000, validated), far inside int.
    stream->configure_ctx(RCC_CLOCK_RATE, static_cast<int>(sampleRate));
    if (config.ssrc) {
        stream->configure_ctx(RCC_SSRC, *config.ssrc);
    }
    return true;
}

void RTPStream::close() {
    if (context == nullptr) {
        return;
    }
    if (session != nullptr) {
        context->destroy_session(session);
    }
    context.reset();
    session = nullptr;
    stream = nullptr;
}
