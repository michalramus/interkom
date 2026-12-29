// RTP packets: building (header, sequence, timestamp, marker after silence, keepalive) and parsing.

#include "check.hpp"
#include "rtp/RtpPacket.hpp"

#include <cstdint>
#include <iostream>
#include <span>
#include <vector>

namespace {

std::uint16_t readSequence(std::span<const std::uint8_t> packet) {
    return static_cast<std::uint16_t>((packet[2] << 8) | packet[3]);
}

std::uint32_t readWord(std::span<const std::uint8_t> packet, std::size_t offset) {
    return (std::uint32_t{packet[offset]} << 24) | (std::uint32_t{packet[offset + 1]} << 16) |
           (std::uint32_t{packet[offset + 2]} << 8) | std::uint32_t{packet[offset + 3]};
}

bool hasMarker(std::span<const std::uint8_t> packet) { return (packet[1] & 0x80) != 0; }

std::int16_t readSample(std::span<const std::uint8_t> packet, std::size_t frameIndex) {
    const std::size_t offset = kRtpHeaderBytes + 2 * frameIndex;
    return static_cast<std::int16_t>((packet[offset] << 8) | packet[offset + 1]);
}

void buildsAudioHeaderAndPayload() {
    RtpPacketizer packetizer{0xA1B2C3D4, 96, 4};
    const std::vector<std::int32_t> samples{1, -2, 40000, -40000};
    const auto packet = packetizer.buildAudio(samples.data());
    CHECK(packet.size() == 12 + 8);
    CHECK(packet[0] == 0x80);
    CHECK((packet[1] & 0x7F) == 96);
    CHECK(readWord(packet, 8) == 0xA1B2C3D4);
    CHECK(readSample(packet, 0) == 1);
    CHECK(readSample(packet, 1) == -2);
    CHECK(readSample(packet, 2) == 32767);
    CHECK(readSample(packet, 3) == -32768);
}

void advancesSequenceAndTimestamp() {
    RtpPacketizer packetizer{1, 96, 4};
    const std::vector<std::int32_t> samples(4, 0);
    const auto firstPacket = packetizer.buildAudio(samples.data());
    const std::uint16_t firstSequence = readSequence(firstPacket);
    const std::uint32_t firstTimestamp = readWord(firstPacket, 4);
    const auto secondPacket = packetizer.buildAudio(samples.data());
    CHECK(readSequence(secondPacket) == static_cast<std::uint16_t>(firstSequence + 1));
    CHECK(readWord(secondPacket, 4) == firstTimestamp + 4);
}

void marksFirstPacketAfterSilence() {
    RtpPacketizer packetizer{1, 96, 4};
    const std::vector<std::int32_t> samples(4, 0);
    CHECK(hasMarker(packetizer.buildAudio(samples.data())));
    const std::uint32_t secondTimestamp = readWord(packetizer.buildAudio(samples.data()), 4);
    CHECK(!hasMarker(packetizer.buildAudio(samples.data())));
    packetizer.skipChunk();
    const auto resumedPacket = packetizer.buildAudio(samples.data());
    CHECK(hasMarker(resumedPacket));
    CHECK(readWord(resumedPacket, 4) == secondTimestamp + 12); // the skipped chunk counts
    packetizer.markTalkspurtStart();
    CHECK(hasMarker(packetizer.buildAudio(samples.data())));
}

void buildsKeepalive() {
    RtpPacketizer packetizer{0x01020304, 96, 4};
    const std::vector<std::int32_t> samples(4, 0);
    const auto audioPacket = packetizer.buildAudio(samples.data());
    const std::uint16_t audioSequence = readSequence(audioPacket);
    const std::uint32_t audioTimestamp = readWord(audioPacket, 4);
    const auto keepalive = packetizer.buildKeepalive();
    CHECK(keepalive.size() == 12);
    CHECK(keepalive[0] == 0x80);
    CHECK(keepalive[1] == 96); // marker 0
    CHECK(readSequence(keepalive) == static_cast<std::uint16_t>(audioSequence + 1));
    CHECK(readWord(keepalive, 4) == audioTimestamp + 4);
    CHECK(readWord(keepalive, 8) == 0x01020304);
    const auto nextAudio = packetizer.buildAudio(samples.data());
    CHECK(readSequence(nextAudio) == static_cast<std::uint16_t>(audioSequence + 2));
    CHECK(readWord(nextAudio, 4) == audioTimestamp + 4);
}

void keepaliveKeepsSilenceMarker() {
    RtpPacketizer packetizer{1, 96, 4};
    const std::vector<std::int32_t> samples(4, 0);
    packetizer.buildKeepalive();
    CHECK(hasMarker(packetizer.buildAudio(samples.data())));
}

// Builds packets with the packetizer and parses them back: SSRC, timestamp, marker, samples.
void parsesBuiltPackets() {
    RtpPacketizer packetizer{0xA1B2C3D4, 96, 4};
    const std::vector<std::int32_t> samples{1, -2, 40000, -40000};
    RtpPacket packet;
    CHECK(parseRtpPacket(packetizer.buildAudio(samples.data()), packet));
    CHECK(packet.ssrc == 0xA1B2C3D4);
    CHECK(packet.timestamp == 0);
    CHECK(packet.isTalkspurtStart);
    CHECK(packet.frames == 4);
    CHECK(packet.samples[0] == 1 && packet.samples[1] == -2);
    CHECK(packet.samples[2] == 32767 && packet.samples[3] == -32768);
    CHECK(parseRtpPacket(packetizer.buildAudio(samples.data()), packet));
    CHECK(!packet.isTalkspurtStart);
    CHECK(packet.timestamp == 4);
    CHECK(parseRtpPacket(packetizer.buildKeepalive(), packet));
    CHECK(packet.frames == 0);
}

// CSRCs, a header extension and padding are skipped; the payload behind them is read.
void skipsCsrcsExtensionAndPadding() {
    std::vector<std::uint8_t> datagram{0xB1, 96, 0, 0, 0, 0, 0, 9, 0, 0, 0, 5}; // padding, extension, one CSRC
    datagram.insert(datagram.end(), {1, 2, 3, 4});                           // CSRC
    datagram.insert(datagram.end(), {0xBE, 0xDE, 0, 1, 9, 9, 9, 9});          // extension of one word
    datagram.insert(datagram.end(), {0x12, 0x34});                           // one sample
    datagram.insert(datagram.end(), {0, 0, 3});                              // three bytes of padding
    RtpPacket packet;
    CHECK(parseRtpPacket(datagram, packet));
    CHECK(packet.ssrc == 5 && packet.timestamp == 9);
    CHECK(packet.frames == 1 && packet.samples[0] == 0x1234);
}

void rejectsMalformedAndOversized() {
    RtpPacketizer packetizer{7, 96, 4};
    const std::vector<std::int32_t> samples(4, 0);
    const auto validSpan = packetizer.buildAudio(samples.data());
    const std::vector<std::uint8_t> validDatagram(validSpan.begin(), validSpan.end());
    RtpPacket packet;
    CHECK(!parseRtpPacket(std::vector<std::uint8_t>{0x80, 96, 0, 1}, packet)); // shorter than a header
    std::vector<std::uint8_t> wrongVersion = validDatagram;
    wrongVersion[0] = 0x40;
    CHECK(!parseRtpPacket(wrongVersion, packet));
    std::vector<std::uint8_t> oddPayload = validDatagram;
    oddPayload.push_back(0);
    CHECK(!parseRtpPacket(oddPayload, packet));
    std::vector<std::uint8_t> cutExtension = validDatagram;
    cutExtension[0] |= 0x10;
    cutExtension.resize(14);
    CHECK(!parseRtpPacket(cutExtension, packet));
    std::vector<std::uint8_t> oversized = validDatagram;
    oversized.resize(kMaxDatagramBytes + 2);
    CHECK(!parseRtpPacket(oversized, packet));
    oversized.resize(kMaxDatagramBytes);
    CHECK(parseRtpPacket(oversized, packet));
    CHECK(packet.frames == (kMaxDatagramBytes - kRtpHeaderBytes) / 2);
}

} // namespace

int main() {
    buildsAudioHeaderAndPayload();
    advancesSequenceAndTimestamp();
    marksFirstPacketAfterSilence();
    buildsKeepalive();
    keepaliveKeepsSilenceMarker();
    parsesBuiltPackets();
    skipsCsrcsExtensionAndPadding();
    rejectsMalformedAndOversized();
    std::cout << "rtp_packet: all tests passed\n";
    return 0;
}
