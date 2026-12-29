// RTP packet building: header fields, sequence, timestamp, marker after silence, keepalive.

#include "check.hpp"
#include "rtp/RtpPacketizer.hpp"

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
    const std::size_t offset = RtpPacketizer::kHeaderBytes + 2 * frameIndex;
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

void usesNewSsrc() {
    RtpPacketizer packetizer{1, 96, 4};
    packetizer.setSsrc(77);
    CHECK(readWord(packetizer.buildKeepalive(), 8) == 77);
}

} // namespace

int main() {
    buildsAudioHeaderAndPayload();
    advancesSequenceAndTimestamp();
    marksFirstPacketAfterSilence();
    buildsKeepalive();
    keepaliveKeepsSilenceMarker();
    usesNewSsrc();
    std::cout << "rtp_packetizer: all tests passed\n";
    return 0;
}
