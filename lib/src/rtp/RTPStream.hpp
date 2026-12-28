#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace uvgrtp {
class context;
class session;
class media_stream;
} // namespace uvgrtp

struct RTPConfig {
    std::string address; // sender: destination, receiver: where to bind
    std::uint16_t port = 0;
    std::optional<std::uint32_t> ssrc; // sender: SSRC to send with, else uvgRTP picks one
};

// One uvgRTP context, session and L16 mono stream, shared by sender and
// receiver. `flags` picks the direction (RCE_SEND_ONLY / RCE_RECEIVE_ONLY).
struct RTPStream {
    std::unique_ptr<uvgrtp::context> context;
    uvgrtp::session* session = nullptr;
    uvgrtp::media_stream* stream = nullptr;

    RTPStream();
    ~RTPStream();
    RTPStream(const RTPStream&) = delete;
    RTPStream& operator=(const RTPStream&) = delete;

    bool open(const RTPConfig& config, int flags, std::uint32_t sampleRate);

    // Destroying the session stops and joins uvgRTP's threads.
    void close();
};
