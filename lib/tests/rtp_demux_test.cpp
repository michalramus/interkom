// One UDP port for many RTP senders: SSRC demux, unknown SSRC drop, runtime register/unregister.

#include "check.hpp"
#include "rtp/RtpDemuxReceiver.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

const char* const kLoopback = "127.0.0.1";

// An RTP packet with L16 samples in network byte order.
std::vector<std::uint8_t> buildPacket(std::uint32_t ssrc, std::uint16_t sequence, std::uint32_t timestamp,
                                      const std::vector<std::int16_t>& samples) {
    std::vector<std::uint8_t> packet{0x80, 96};
    packet.push_back(static_cast<std::uint8_t>(sequence >> 8));
    packet.push_back(static_cast<std::uint8_t>(sequence));
    for (std::uint32_t word : {timestamp, ssrc}) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            packet.push_back(static_cast<std::uint8_t>(word >> shift));
        }
    }
    for (std::int16_t sample : samples) {
        auto bits = static_cast<std::uint16_t>(sample);
        packet.push_back(static_cast<std::uint8_t>(bits >> 8));
        packet.push_back(static_cast<std::uint8_t>(bits));
    }
    return packet;
}

// Polls until the condition holds or two seconds pass.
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

// What one registered SSRC received.
struct StreamRecord {
    std::atomic<int> packetCount{0};
    std::atomic<std::uint32_t> lastTimestamp{0};
    std::atomic<int> firstSample{0};
    std::atomic<int> lastFrames{0};
    std::atomic<bool> isRetired{false};
    std::atomic<bool> lastIsTalkspurtStart{false};
    std::atomic<int> lastSourcePort{0};
    std::atomic<bool> isLastSourceLoopback{false};
};

RtpDemuxReceiver::Callback makeRecorder(StreamRecord& record) {
    return [&record](std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                     bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint) {
        CHECK(!record.isRetired.load());
        record.lastSourcePort.store(RtpDemuxReceiver::getPort(sourceEndpoint));
        record.isLastSourceLoopback.store(
            RtpDemuxReceiver::isSameAddress(sourceEndpoint, *RtpDemuxReceiver::resolveEndpoint(kLoopback, 0)));
        record.lastIsTalkspurtStart.store(isTalkspurtStart);
        record.lastTimestamp.store(timestamp);
        record.firstSample.store(frames > 0 ? samples[0] : 0);
        record.lastFrames.store(frames);
        record.packetCount.fetch_add(1);
    };
}

UdpEndpoint getEndpointOf(const RtpDemuxReceiver& receiver) {
    std::optional<UdpEndpoint> endpoint = RtpDemuxReceiver::resolveEndpoint(kLoopback, receiver.getLocalPort());
    CHECK(endpoint.has_value());
    return *endpoint;
}

void sendersWithDistinctSsrcsShareOnePort() {
    RtpDemuxReceiver server(8);
    CHECK(server.start(kLoopback, 0));
    CHECK(server.getLocalPort() != 0);
    UdpEndpoint serverEndpoint = getEndpointOf(server);

    std::vector<std::uint32_t> ssrcs{1001, 2002, 3003};
    std::vector<std::unique_ptr<StreamRecord>> records;
    std::vector<std::unique_ptr<RtpDemuxReceiver>> senders;
    for (std::uint32_t ssrc : ssrcs) {
        records.push_back(std::make_unique<StreamRecord>());
        CHECK(server.registerSsrc(ssrc, makeRecorder(*records.back())));
        senders.push_back(std::make_unique<RtpDemuxReceiver>(1));
        CHECK(senders.back()->start(kLoopback, 0));
    }
    RtpDemuxReceiver strangerSender(1);
    CHECK(strangerSender.start(kLoopback, 0));

    for (std::uint16_t sequence = 0; sequence < 5; ++sequence) {
        for (std::size_t senderIndex = 0; senderIndex < ssrcs.size(); ++senderIndex) {
            auto sampleValue = static_cast<std::int16_t>(-1000 * static_cast<int>(senderIndex + 1));
            std::vector<std::uint8_t> packet =
                buildPacket(ssrcs[senderIndex], sequence, sequence * 32u, std::vector<std::int16_t>(32, sampleValue));
            CHECK(senders[senderIndex]->sendTo(serverEndpoint, packet));
        }
        CHECK(strangerSender.sendTo(serverEndpoint, buildPacket(4004, sequence, 0, {1, 2})));
    }

    CHECK(waitUntil([&] {
        return records[0]->packetCount == 5 && records[1]->packetCount == 5 && records[2]->packetCount == 5 &&
               server.getUnknownSsrcCount() == 5;
    }));
    for (std::size_t senderIndex = 0; senderIndex < ssrcs.size(); ++senderIndex) {
        CHECK(records[senderIndex]->firstSample == -1000 * static_cast<int>(senderIndex + 1));
        CHECK(records[senderIndex]->lastFrames == 32);
        CHECK(records[senderIndex]->lastTimestamp == 4 * 32u);
    }
}

// The RTP marker bit reaches the callback.
void markerBitIsPassedOn() {
    RtpDemuxReceiver server(2);
    CHECK(server.start(kLoopback, 0));
    StreamRecord record;
    CHECK(server.registerSsrc(88, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));
    std::vector<std::uint8_t> markedPacket = buildPacket(88, 0, 0, {5});
    markedPacket[1] |= 0x80;
    CHECK(sender.sendTo(getEndpointOf(server), markedPacket));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(record.lastIsTalkspurtStart.load());
    CHECK(sender.sendTo(getEndpointOf(server), buildPacket(88, 1, 1, {5})));
    CHECK(waitUntil([&] { return record.packetCount == 2; }));
    CHECK(!record.lastIsTalkspurtStart.load());
}

// Sending never waits; normal sends arrive and none is counted as dropped.
void sendDoesNotDropNormally() {
    RtpDemuxReceiver server(2);
    CHECK(server.start(kLoopback, 0));
    StreamRecord record;
    CHECK(server.registerSsrc(99, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));
    for (std::uint16_t sequence = 0; sequence < 20; ++sequence) {
        CHECK(sender.sendTo(getEndpointOf(server), buildPacket(99, sequence, sequence, {5})));
    }
    CHECK(waitUntil([&] { return record.packetCount == 20; }));
    CHECK(sender.getSendDroppedCount() == 0);
}

// An RTP packet without payload is a keepalive: delivered with zero frames and its source.
void keepaliveIsDeliveredWithSource() {
    RtpDemuxReceiver server(2);
    CHECK(server.start(kLoopback, 0));
    StreamRecord record;
    CHECK(server.registerSsrc(55, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));
    CHECK(sender.sendTo(getEndpointOf(server), buildPacket(55, 0, 0, {})));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(record.lastFrames == 0);
    CHECK(record.lastSourcePort == sender.getLocalPort());
    CHECK(record.isLastSourceLoopback.load());
    CHECK(server.getMalformedCount() == 0);
}

void endpointHelpersCompareAndFormat() {
    const UdpEndpoint ipv4Endpoint = *RtpDemuxReceiver::resolveEndpoint("127.0.0.1", 5004);
    const UdpEndpoint mappedEndpoint = *RtpDemuxReceiver::resolveEndpoint("::ffff:127.0.0.1", 6000);
    const UdpEndpoint otherEndpoint = *RtpDemuxReceiver::resolveEndpoint("127.0.0.2", 5004);
    CHECK(RtpDemuxReceiver::isSameAddress(ipv4Endpoint, mappedEndpoint));
    CHECK(!RtpDemuxReceiver::isSameAddress(ipv4Endpoint, otherEndpoint));
    CHECK(RtpDemuxReceiver::isSameEndpoint(ipv4Endpoint, *RtpDemuxReceiver::resolveEndpoint("::ffff:127.0.0.1", 5004)));
    CHECK(!RtpDemuxReceiver::isSameEndpoint(ipv4Endpoint, mappedEndpoint));
    CHECK(RtpDemuxReceiver::getPort(mappedEndpoint) == 6000);
    CHECK(RtpDemuxReceiver::formatEndpoint(ipv4Endpoint) == "127.0.0.1:5004");
    CHECK(RtpDemuxReceiver::formatEndpoint(mappedEndpoint) == "127.0.0.1:6000");
    CHECK(RtpDemuxReceiver::formatEndpoint(*RtpDemuxReceiver::resolveEndpoint("::1", 7)) == "[::1]:7");
}

void malformedPacketsAreDroppedAndCounted() {
    RtpDemuxReceiver server(2);
    CHECK(server.start(kLoopback, 0));
    StreamRecord record;
    CHECK(server.registerSsrc(77, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));
    UdpEndpoint serverEndpoint = getEndpointOf(server);

    std::vector<std::uint8_t> shortPacket{0x80, 96, 0, 1};
    std::vector<std::uint8_t> wrongVersion = buildPacket(77, 0, 0, {1});
    wrongVersion[0] = 0x40;
    std::vector<std::uint8_t> oddPayload = buildPacket(77, 0, 0, {1});
    oddPayload.push_back(0);
    CHECK(sender.sendTo(serverEndpoint, shortPacket));
    CHECK(sender.sendTo(serverEndpoint, wrongVersion));
    CHECK(sender.sendTo(serverEndpoint, oddPayload));
    CHECK(sender.sendTo(serverEndpoint, buildPacket(77, 1, 0, {5})));

    CHECK(waitUntil([&] { return server.getMalformedCount() == 3 && record.packetCount == 1; }));
    CHECK(record.firstSample == 5);
}

void registrationRejectsDuplicatesAndFullTable() {
    RtpDemuxReceiver server(2);
    StreamRecord record;
    CHECK(server.registerSsrc(1, makeRecorder(record)));
    CHECK(!server.registerSsrc(1, makeRecorder(record)));
    CHECK(server.registerSsrc(2, makeRecorder(record)));
    CHECK(!server.registerSsrc(3, makeRecorder(record)));
    CHECK(!server.unregisterSsrc(3));
    CHECK(server.unregisterSsrc(1));
    CHECK(!server.unregisterSsrc(1));
    CHECK(server.registerSsrc(3, makeRecorder(record)));
}

void ssrcsComeAndGoWhilePacketsFlow() {
    RtpDemuxReceiver server(4);
    CHECK(server.start(kLoopback, 0));
    UdpEndpoint serverEndpoint = getEndpointOf(server);
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));

    std::atomic<bool> isSending{true};
    std::thread senderThread([&] {
        std::uint16_t sequence = 0;
        while (isSending) {
            sender.sendTo(serverEndpoint, buildPacket(1, sequence, 0, {1}));
            sender.sendTo(serverEndpoint, buildPacket(2, sequence, 0, {2}));
            ++sequence;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });

    auto firstRecord = std::make_unique<StreamRecord>();
    CHECK(server.registerSsrc(1, makeRecorder(*firstRecord)));
    CHECK(waitUntil([&] { return firstRecord->packetCount > 0 && server.getUnknownSsrcCount() > 0; }));

    for (int cycle = 0; cycle < 200; ++cycle) {
        auto secondRecord = std::make_unique<StreamRecord>();
        CHECK(server.registerSsrc(2, makeRecorder(*secondRecord)));
        if (cycle % 50 == 0) {
            CHECK(waitUntil([&] { return secondRecord->packetCount > 0; }));
        }
        CHECK(server.unregisterSsrc(2));
        secondRecord->isRetired = true;
    }

    CHECK(server.unregisterSsrc(1));
    firstRecord->isRetired = true;
    int retiredCount = firstRecord->packetCount;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(firstRecord->packetCount == retiredCount);

    StreamRecord returningRecord;
    CHECK(server.registerSsrc(1, makeRecorder(returningRecord)));
    CHECK(waitUntil([&] { return returningRecord.packetCount > 0; }));

    isSending = false;
    senderThread.join();
    server.stop();
}

// The socket gets the requested receive buffer, or what the OS allows.
void receiveBufferIsEnlarged() {
    RtpDemuxReceiver server(1);
    CHECK(server.getReceiveBufferBytes() == 0);
    RtpDemuxConfig config;
    config.receiveBufferBytes = 1 << 20;
    CHECK(server.start(kLoopback, 0, config));
    CHECK(server.getReceiveBufferBytes() >= (1 << 19));
}

// A datagram over the size limit is dropped as malformed, even when its header is valid.
void oversizedDatagramIsDropped() {
    RtpDemuxReceiver server(1);
    CHECK(server.start(kLoopback, 0));
    StreamRecord record;
    CHECK(server.registerSsrc(5, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));

    CHECK(sender.sendTo(getEndpointOf(server), buildPacket(5, 0, 0, std::vector<std::int16_t>(1494, 7))));
    CHECK(waitUntil([&] { return server.getMalformedCount() == 1; }));
    CHECK(record.packetCount == 0);
    CHECK(sender.sendTo(getEndpointOf(server), buildPacket(5, 1, 0, std::vector<std::int16_t>(32, 7))));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(server.getMalformedCount() == 1);
}

#ifndef _WIN32
// Replies leave from the receiving port, so a client sees one server address.
void checkSendToLeavesFromTheBoundPort(const char* bindAddress) {
    RtpDemuxReceiver server(1);
    CHECK(server.start(bindAddress, 0));

    int clientSocket = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(clientSocket >= 0);
    sockaddr_in clientAddress{};
    clientAddress.sin_family = AF_INET;
    clientAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::bind(clientSocket, reinterpret_cast<sockaddr*>(&clientAddress), sizeof(clientAddress)) == 0);
    socklen_t addressLength = sizeof(clientAddress);
    CHECK(::getsockname(clientSocket, reinterpret_cast<sockaddr*>(&clientAddress), &addressLength) == 0);

    std::optional<UdpEndpoint> clientEndpoint =
        RtpDemuxReceiver::resolveEndpoint(kLoopback, ntohs(clientAddress.sin_port));
    CHECK(clientEndpoint.has_value());
    std::vector<std::uint8_t> packet = buildPacket(9, 0, 0, {3});
    CHECK(server.sendTo(*clientEndpoint, packet));

    std::array<std::uint8_t, 64> receiveBuffer{};
    sockaddr_in senderAddress{};
    socklen_t senderLength = sizeof(senderAddress);
    ssize_t receivedSize = ::recvfrom(clientSocket, receiveBuffer.data(), receiveBuffer.size(), 0,
                                      reinterpret_cast<sockaddr*>(&senderAddress), &senderLength);
    CHECK(receivedSize == static_cast<ssize_t>(packet.size()));
    CHECK(ntohs(senderAddress.sin_port) == server.getLocalPort());
    ::close(clientSocket);
}

void sendToLeavesFromTheBoundPort() { checkSendToLeavesFromTheBoundPort(kLoopback); }

// A dual-stack socket takes IPv4 senders and sends to IPv4 endpoints; skipped without IPv6.
void dualStackSocketServesIpv4Peers() {
    RtpDemuxReceiver probe(1);
    if (!probe.start("::", 0)) {
        std::cout << "rtp_demux: no IPv6, dual-stack test skipped\n";
        return;
    }
    probe.stop();
    checkSendToLeavesFromTheBoundPort("::");

    RtpDemuxReceiver server(1);
    CHECK(server.start("::", 0));
    StreamRecord record;
    CHECK(server.registerSsrc(6, makeRecorder(record)));
    RtpDemuxReceiver sender(1);
    CHECK(sender.start(kLoopback, 0));
    CHECK(sender.sendTo(getEndpointOf(server), buildPacket(6, 0, 0, {1, 2, 3})));
    CHECK(waitUntil([&] { return record.packetCount == 1; }));
    CHECK(record.isLastSourceLoopback.load());
    CHECK(record.lastSourcePort == sender.getLocalPort());
}
#endif

} // namespace

int main() {
    sendersWithDistinctSsrcsShareOnePort();
    markerBitIsPassedOn();
    sendDoesNotDropNormally();
    keepaliveIsDeliveredWithSource();
    endpointHelpersCompareAndFormat();
    malformedPacketsAreDroppedAndCounted();
    registrationRejectsDuplicatesAndFullTable();
    ssrcsComeAndGoWhilePacketsFlow();
    oversizedDatagramIsDropped();
    receiveBufferIsEnlarged();
#ifndef _WIN32
    sendToLeavesFromTheBoundPort();
    dualStackSocketServesIpv4Peers();
#endif
    std::cout << "rtp_demux: ok\n";
    return 0;
}
