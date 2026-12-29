// The client's one UDP socket: send and receive on one port, only the server's packets, one SSRC at a time.

#include "check.hpp"
#include "rtp/ClientRtpSocket.hpp"
#include "rtp/RtpDemuxReceiver.hpp"
#include "rtp/RtpPacketizer.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>

namespace {

const char* const kLoopback = "127.0.0.1";

bool waitUntil(const std::function<bool()>& condition) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return condition();
}

// What the client socket handed on.
struct ReceivedRecord {
    std::atomic<int> packetCount{0};
    std::atomic<int> firstSample{0};
    std::atomic<bool> lastIsTalkspurtStart{false};
};

ClientRtpSocket::Callback makeRecorder(ReceivedRecord& record) {
    return [&record](std::uint32_t, const std::int16_t* samples, std::uint16_t frames, bool isTalkspurtStart) {
        record.firstSample.store(frames > 0 ? samples[0] : 0);
        record.lastIsTalkspurtStart.store(isTalkspurtStart);
        record.packetCount.fetch_add(1);
    };
}

UdpEndpoint getClientEndpoint(const ClientRtpSocket& clientSocket) {
    return *RtpDemuxReceiver::resolveEndpoint(kLoopback, clientSocket.getLocalPort());
}

std::vector<std::int32_t> makeSamples(std::int32_t sampleValue) { return std::vector<std::int32_t>(4, sampleValue); }

void sendsAndReceivesOnOnePort() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    std::atomic<int> serverPacketCount{0};
    std::atomic<int> serverSourcePort{0};
    CHECK(server.registerSsrc(42, [&](std::uint32_t, const std::int16_t*, std::uint16_t, bool,
                                      const UdpEndpoint& sourceEndpoint) {
        serverSourcePort.store(RtpDemuxReceiver::getPort(sourceEndpoint));
        serverPacketCount.fetch_add(1);
    }));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));
    CHECK(clientSocket.getLocalPort() != 0);

    RtpPacketizer clientPacketizer{42, 96, 4};
    CHECK(clientSocket.send(clientPacketizer.buildKeepalive()));
    CHECK(waitUntil([&] { return serverPacketCount == 1; }));
    CHECK(serverSourcePort == clientSocket.getLocalPort());

    RtpPacketizer mixPacketizer{500, 96, 4};
    CHECK(server.sendTo(getClientEndpoint(clientSocket), mixPacketizer.buildAudio(makeSamples(7).data())));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(record.firstSample == 7);
    CHECK(record.lastIsTalkspurtStart);
}

void ignoresOtherEndpoints() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    RtpDemuxReceiver stranger(1);
    CHECK(stranger.start(kLoopback, 0));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));

    RtpPacketizer strangerPacketizer{500, 96, 4};
    CHECK(stranger.sendTo(getClientEndpoint(clientSocket), strangerPacketizer.buildAudio(makeSamples(1).data())));
    CHECK(waitUntil([&] { return clientSocket.getForeignPacketCount() == 1; }));
    RtpPacketizer mixPacketizer{500, 96, 4};
    CHECK(server.sendTo(getClientEndpoint(clientSocket), mixPacketizer.buildAudio(makeSamples(2).data())));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(record.firstSample == 2);
}

void followsOneSsrcUntilMarker() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));
    const UdpEndpoint clientEndpoint = getClientEndpoint(clientSocket);

    RtpPacketizer firstPacketizer{500, 96, 4};
    CHECK(server.sendTo(clientEndpoint, firstPacketizer.buildAudio(makeSamples(1).data())));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    RtpPacketizer secondPacketizer{600, 96, 4};
    secondPacketizer.buildAudio(makeSamples(0).data()); // uses up the marker
    CHECK(server.sendTo(clientEndpoint, secondPacketizer.buildAudio(makeSamples(2).data())));
    CHECK(waitUntil([&] { return clientSocket.getForeignPacketCount() == 1; }));
    CHECK(record.packetCount == 1);

    secondPacketizer.markTalkspurtStart();
    CHECK(server.sendTo(clientEndpoint, secondPacketizer.buildAudio(makeSamples(3).data())));
    CHECK(waitUntil([&] { return record.packetCount == 2; }));
    CHECK(record.firstSample == 3);
    CHECK(record.lastIsTalkspurtStart);
}

void sendMixPackets(RtpDemuxReceiver& server, const UdpEndpoint& clientEndpoint, RtpPacketizer& packetizer,
                    int packetCount, std::int32_t sampleValue) {
    for (int packetIndex = 0; packetIndex < packetCount; ++packetIndex) {
        CHECK(server.sendTo(clientEndpoint, packetizer.buildAudio(makeSamples(sampleValue).data())));
    }
}

void takesOverAfterEightPacketsInARow() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));
    const UdpEndpoint clientEndpoint = getClientEndpoint(clientSocket);

    RtpPacketizer firstPacketizer{500, 96, 4};
    sendMixPackets(server, clientEndpoint, firstPacketizer, 1, 1);
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    RtpPacketizer secondPacketizer{600, 96, 4};
    secondPacketizer.buildAudio(makeSamples(0).data()); // uses up the marker
    sendMixPackets(server, clientEndpoint, secondPacketizer, 7, 2);
    CHECK(waitUntil([&] { return clientSocket.getForeignPacketCount() == 7; }));
    CHECK(record.packetCount == 1);
    sendMixPackets(server, clientEndpoint, secondPacketizer, 1, 3);
    CHECK(waitUntil([&] { return record.packetCount == 2; }));
    CHECK(record.firstSample == 3);
    CHECK(record.lastIsTalkspurtStart);
}

void doesNotTakeOverInterleavedPackets() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));
    const UdpEndpoint clientEndpoint = getClientEndpoint(clientSocket);

    RtpPacketizer firstPacketizer{500, 96, 4};
    RtpPacketizer secondPacketizer{600, 96, 4};
    secondPacketizer.buildAudio(makeSamples(0).data());
    sendMixPackets(server, clientEndpoint, firstPacketizer, 1, 1);
    for (int roundIndex = 0; roundIndex < 3; ++roundIndex) {
        sendMixPackets(server, clientEndpoint, secondPacketizer, 3, 2);
        sendMixPackets(server, clientEndpoint, firstPacketizer, 1, 1);
    }
    CHECK(waitUntil([&] { return record.packetCount == 4; }));
    CHECK(clientSocket.getForeignPacketCount() == 9);
    CHECK(record.firstSample == 1);
}

void takesOverAfterLockedSsrcIsSilent() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    ReceivedRecord record;
    ClientRtpSocket clientSocket{makeRecorder(record)};
    CHECK(clientSocket.start(kLoopback, 0, kLoopback, server.getLocalPort()));
    const UdpEndpoint clientEndpoint = getClientEndpoint(clientSocket);

    RtpPacketizer firstPacketizer{500, 96, 4};
    sendMixPackets(server, clientEndpoint, firstPacketizer, 1, 1);
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    RtpPacketizer secondPacketizer{600, 96, 4};
    secondPacketizer.buildAudio(makeSamples(0).data());
    sendMixPackets(server, clientEndpoint, secondPacketizer, 1, 2);
    CHECK(waitUntil([&] { return record.packetCount == 2; }));
    CHECK(record.firstSample == 2);
}

} // namespace

int main() {
    sendsAndReceivesOnOnePort();
    ignoresOtherEndpoints();
    followsOneSsrcUntilMarker();
    takesOverAfterEightPacketsInARow();
    doesNotTakeOverInterleavedPackets();
    takesOverAfterLockedSsrcIsSilent();
    std::cout << "client_rtp_socket: all tests passed\n";
    return 0;
}
