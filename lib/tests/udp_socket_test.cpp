// One bound UDP socket: endpoint helpers, send and receive on one port, IPv4 peers on a dual-stack socket.

#include "check.hpp"
#include "rtp/UdpSocket.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

const char* const kLoopback = "127.0.0.1";
constexpr int kTimeoutMs{1000};

void endpointHelpersCompareAndFormat() {
    const UdpEndpoint ipv4Endpoint = *resolveEndpoint("127.0.0.1", 5004);
    const UdpEndpoint mappedEndpoint = *resolveEndpoint("::ffff:127.0.0.1", 6000);
    const UdpEndpoint otherEndpoint = *resolveEndpoint("127.0.0.2", 5004);
    CHECK(isSameAddress(ipv4Endpoint, mappedEndpoint));
    CHECK(!isSameAddress(ipv4Endpoint, otherEndpoint));
    CHECK(isSameEndpoint(ipv4Endpoint, *resolveEndpoint("::ffff:127.0.0.1", 5004)));
    CHECK(!isSameEndpoint(ipv4Endpoint, mappedEndpoint));
    CHECK(getEndpointPort(mappedEndpoint) == 6000);
    CHECK(formatEndpoint(ipv4Endpoint) == "127.0.0.1:5004");
    CHECK(formatEndpoint(mappedEndpoint) == "127.0.0.1:6000");
    CHECK(formatEndpoint(*resolveEndpoint("::1", 7)) == "[::1]:7");
    CHECK(!resolveEndpoint("not-an-ip", 7).has_value());
}

// A datagram sent to the receiver arrives whole, from the sender's bound port, with nothing dropped.
void checkSendAndReceive(const char* receiverAddress) {
    UdpSocket receiver;
    CHECK(receiver.open(receiverAddress, 0));
    CHECK(receiver.getLocalPort() != 0);
    UdpSocket sender;
    CHECK(sender.open(kLoopback, 0));

    const std::vector<std::uint8_t> datagram{1, 2, 3, 4, 5};
    for (int sendIndex = 0; sendIndex < 20; ++sendIndex) {
        CHECK(sender.sendTo(*resolveEndpoint(kLoopback, receiver.getLocalPort()), datagram));
    }
    std::array<std::uint8_t, 64> buffer{};
    UdpEndpoint sourceEndpoint;
    for (int receiveIndex = 0; receiveIndex < 20; ++receiveIndex) {
        CHECK(receiver.receive(buffer, sourceEndpoint, kTimeoutMs) == datagram.size());
    }
    CHECK(buffer[4] == 5);
    CHECK(isSameEndpoint(sourceEndpoint, *resolveEndpoint(kLoopback, sender.getLocalPort())));
    CHECK(sender.getSendDroppedCount() == 0);

    // Replies leave from the receiving port, so a client sees one server address.
    CHECK(receiver.sendTo(sourceEndpoint, datagram));
    CHECK(sender.receive(buffer, sourceEndpoint, kTimeoutMs) == datagram.size());
    CHECK(getEndpointPort(sourceEndpoint) == receiver.getLocalPort());
}

void sendsAndReceivesOnOnePort() { checkSendAndReceive(kLoopback); }

// A dual-stack socket takes IPv4 senders and sends to IPv4 endpoints; skipped without IPv6.
void dualStackSocketServesIpv4Peers() {
    UdpSocket probe;
    if (!probe.open("::", 0)) {
        std::cout << "udp_socket: no IPv6, dual-stack test skipped\n";
        return;
    }
    probe.close();
    checkSendAndReceive("::");
}

void receiveTimesOutAndClosedSocketFails() {
    UdpSocket socket;
    std::array<std::uint8_t, 8> buffer{};
    UdpEndpoint sourceEndpoint;
    CHECK(!socket.sendTo(*resolveEndpoint(kLoopback, 9), buffer));
    CHECK(socket.getLocalPort() == 0);
    CHECK(socket.open(kLoopback, 0));
    CHECK(!socket.open(kLoopback, 0));
    CHECK(socket.receive(buffer, sourceEndpoint, 10) == 0);
    socket.close();
    CHECK(socket.getLocalPort() == 0);
    CHECK(!socket.open("not-an-ip", 0));
}

} // namespace

int main() {
    endpointHelpersCompareAndFormat();
    sendsAndReceivesOnOnePort();
    dualStackSocketServesIpv4Peers();
    receiveTimesOutAndClosedSocketFails();
    std::cout << "udp_socket: ok\n";
    return 0;
}
