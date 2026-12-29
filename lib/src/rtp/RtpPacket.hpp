#pragma once

#include "audio/AudioConfig.hpp"
#include "rtp/UdpSocket.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

constexpr std::size_t kRtpHeaderBytes{12};
constexpr std::size_t kMaxDatagramBytes{2048}; // longer datagrams are dropped

// One received RTP packet with its L16 samples; frames is 0 for a keepalive, a packet without payload.
struct RtpPacket {
    std::uint32_t ssrc = 0;
    std::uint32_t timestamp = 0;
    bool isTalkspurtStart = false; // the marker bit: the sender was silent before this packet
    std::uint16_t frames = 0;
    std::array<std::int16_t, (kMaxDatagramBytes - kRtpHeaderBytes) / 2> samples{};
};

// Reads an RTP packet with an L16 payload; false if the datagram is not one or is too long.
// CSRCs, a header extension and padding are skipped.
bool parseRtpPacket(std::span<const std::uint8_t> datagram, RtpPacket& packet);

// Settings of a thread that receives RTP.
struct RtpReceiveConfig {
    int receiveBufferBytes = 4 * 1024 * 1024; // the OS may grant less
    int rtPriorityOffset = 10;
    std::uint32_t chunkPeriodNs = 2'666'666; // period for the real-time priority on macOS
};

// Waits a short while for one valid RTP packet on the socket; false if none came.
// Never allocates.
bool receiveRtpPacket(UdpSocket& socket, RtpPacket& packet, UdpEndpoint& sourceEndpoint);

// Builds the RTP packets of one L16 stream: header, sequence, timestamp, marker after silence.
// One thread builds; it never allocates.
class RtpPacketizer {
  public:
    static constexpr std::size_t kMaxPacketBytes{kRtpHeaderBytes + std::size_t{2} * kMaxFrames};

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
