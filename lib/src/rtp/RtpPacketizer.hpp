#pragma once

#include "audio/AudioConfig.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// Builds the RTP packets of one L16 stream: header, sequence, timestamp, marker after silence.
// One thread builds; it never allocates.
class RtpPacketizer {
  public:
    static constexpr std::size_t kHeaderBytes{12};
    static constexpr std::size_t kMaxPacketBytes{kHeaderBytes + std::size_t{2} * kMaxFrames};

    RtpPacketizer(std::uint32_t ssrc, std::uint8_t payloadType, std::uint16_t framesPerChunk);

    // One chunk of framesPerChunk samples, saturated to L16; marked if it follows silence.
    // The span is valid until the next build.
    std::span<const std::uint8_t> buildAudio(const std::int32_t* samples);
    // A header-only packet with the next audio's timestamp and marker 0; the silence goes on.
    std::span<const std::uint8_t> buildKeepalive();
    // A chunk passed without audio: time goes on and the next audio is marked.
    void skipChunk();
    // Marks the next audio, as after silence.
    void markTalkspurtStart();

    void setSsrc(std::uint32_t ssrc);
    std::uint32_t getSsrc() const { return ssrc_; }

  private:
    void writeHeader(bool hasMarker);

    std::uint32_t ssrc_;
    std::uint8_t payloadType_;
    std::uint16_t framesPerChunk_;
    std::uint16_t sequence_ = 0;
    std::uint32_t timestamp_ = 0;
    bool isTalkspurtStart_ = true;
    std::array<std::uint8_t, kMaxPacketBytes> packet_{};
};
