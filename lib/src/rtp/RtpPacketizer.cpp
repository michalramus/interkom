#include "rtp/RtpPacketizer.hpp"

#include "Converters.hpp"

RtpPacketizer::RtpPacketizer(std::uint32_t ssrc, std::uint8_t payloadType, std::uint16_t framesPerChunk)
    : ssrc_(ssrc), payloadType_(payloadType), framesPerChunk_(framesPerChunk) {}

std::span<const std::uint8_t> RtpPacketizer::buildAudio(const std::int32_t* samples) {
    writeHeader(isTalkspurtStart_);
    for (std::uint16_t frameIndex = 0; frameIndex < framesPerChunk_; ++frameIndex) {
        writeL16BigEndian(samples[frameIndex], &packet_[kHeaderBytes + std::size_t{2} * frameIndex]);
    }
    ++sequence_;
    timestamp_ += framesPerChunk_;
    isTalkspurtStart_ = false;
    return {packet_.data(), kHeaderBytes + std::size_t{2} * framesPerChunk_};
}

std::span<const std::uint8_t> RtpPacketizer::buildKeepalive() {
    writeHeader(false);
    ++sequence_;
    return {packet_.data(), kHeaderBytes};
}

void RtpPacketizer::skipChunk() {
    timestamp_ += framesPerChunk_;
    isTalkspurtStart_ = true;
}

void RtpPacketizer::markTalkspurtStart() { isTalkspurtStart_ = true; }

void RtpPacketizer::setSsrc(std::uint32_t ssrc) { ssrc_ = ssrc; }

// Writes version 2, no padding, extension or CSRCs.
void RtpPacketizer::writeHeader(bool hasMarker) {
    packet_[0] = 0x80;
    packet_[1] = static_cast<std::uint8_t>((payloadType_ & 0x7F) | (hasMarker ? 0x80 : 0));
    packet_[2] = static_cast<std::uint8_t>(sequence_ >> 8);
    packet_[3] = static_cast<std::uint8_t>(sequence_);
    for (int byteIndex = 0; byteIndex < 4; ++byteIndex) {
        const int shift = 24 - 8 * byteIndex;
        packet_[4 + byteIndex] = static_cast<std::uint8_t>(timestamp_ >> shift);
        packet_[8 + byteIndex] = static_cast<std::uint8_t>(ssrc_ >> shift);
    }
}
