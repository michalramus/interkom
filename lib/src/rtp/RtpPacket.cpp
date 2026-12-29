#include "rtp/RtpPacket.hpp"

#include "Converters.hpp"

namespace {

constexpr int kReceiveTimeoutMs{20}; // how often a receive thread checks for stop

std::uint16_t readBigEndian16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

std::uint32_t readBigEndian32(const std::uint8_t* bytes) {
    return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) | (std::uint32_t{bytes[2]} << 8) |
           std::uint32_t{bytes[3]};
}

} // namespace

bool parseRtpPacket(std::span<const std::uint8_t> datagram, RtpPacket& packet) {
    if (datagram.size() < kRtpHeaderBytes || datagram.size() > kMaxDatagramBytes || (datagram[0] >> 6) != 2) {
        return false;
    }
    std::size_t payloadStart = kRtpHeaderBytes + std::size_t{4} * (datagram[0] & 0x0F);
    if ((datagram[0] & 0x10) != 0) {
        if (datagram.size() < payloadStart + 4) {
            return false;
        }
        payloadStart += 4 + std::size_t{4} * readBigEndian16(&datagram[payloadStart + 2]);
    }
    std::size_t payloadEnd = datagram.size();
    if ((datagram[0] & 0x20) != 0) {
        const std::size_t paddingBytes = datagram.back();
        payloadEnd = paddingBytes <= payloadEnd ? payloadEnd - paddingBytes : 0;
    }
    if (payloadEnd < payloadStart || (payloadEnd - payloadStart) % 2 != 0) {
        return false;
    }
    packet.isTalkspurtStart = (datagram[1] & 0x80) != 0;
    packet.timestamp = readBigEndian32(&datagram[4]);
    packet.ssrc = readBigEndian32(&datagram[8]);
    packet.frames = static_cast<std::uint16_t>((payloadEnd - payloadStart) / 2);
    for (std::size_t frameIndex = 0; frameIndex < packet.frames; ++frameIndex) {
        packet.samples[frameIndex] = static_cast<std::int16_t>(readBigEndian16(&datagram[payloadStart + 2 * frameIndex]));
    }
    return true;
}

bool receiveRtpPacket(UdpSocket& socket, RtpPacket& packet, UdpEndpoint& sourceEndpoint) {
    // One byte over the limit tells a datagram that fills it from one that fits.
    std::array<std::uint8_t, kMaxDatagramBytes + 1> datagram;
    const std::size_t datagramBytes = socket.receive(datagram, sourceEndpoint, kReceiveTimeoutMs);
    return datagramBytes > 0 && parseRtpPacket(std::span(datagram).first(datagramBytes), packet);
}

RtpPacketizer::RtpPacketizer(std::uint32_t ssrc, std::uint8_t payloadType, std::uint16_t framesPerChunk)
    : ssrc_(ssrc), payloadType_(payloadType), framesPerChunk_(framesPerChunk) {}

std::span<const std::uint8_t> RtpPacketizer::buildAudio(const std::int32_t* samples) {
    writeHeader(isTalkspurtStart_);
    for (std::uint16_t frameIndex = 0; frameIndex < framesPerChunk_; ++frameIndex) {
        writeL16BigEndian(samples[frameIndex], &packet_[kRtpHeaderBytes + std::size_t{2} * frameIndex]);
    }
    ++sequence_;
    timestamp_ += framesPerChunk_;
    isTalkspurtStart_ = false;
    return {packet_.data(), kRtpHeaderBytes + std::size_t{2} * framesPerChunk_};
}

std::span<const std::uint8_t> RtpPacketizer::buildKeepalive() {
    writeHeader(false);
    ++sequence_;
    return {packet_.data(), kRtpHeaderBytes};
}

void RtpPacketizer::skipChunk() {
    timestamp_ += framesPerChunk_;
    isTalkspurtStart_ = true;
}

void RtpPacketizer::markTalkspurtStart() { isTalkspurtStart_ = true; }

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
