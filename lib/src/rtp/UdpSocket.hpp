#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

// A UDP address and port: a sockaddr_in or sockaddr_in6.
struct UdpEndpoint {
    alignas(8) std::array<std::byte, 32> storage{};
    std::uint32_t length = 0;
};

// A numeric address and port; an IPv4 one works on a dual-stack socket too.
std::optional<UdpEndpoint> resolveEndpoint(const std::string& address, std::uint16_t port);
// Whether both have the same IP, ports ignored; an IPv4-mapped IPv6 address equals its IPv4 address.
bool isSameAddress(const UdpEndpoint& left, const UdpEndpoint& right);
// Same IP and port.
bool isSameEndpoint(const UdpEndpoint& left, const UdpEndpoint& right);
std::uint16_t getEndpointPort(const UdpEndpoint& endpoint);
// "ip:port", "[ip6]:port" for IPv6.
std::string formatEndpoint(const UdpEndpoint& endpoint);

// One bound, non-blocking UDP socket; bound to an IPv6 address it serves IPv4 peers too.
//
// Threads: one thread opens and closes; one thread may send and one receive, but not during close().
class UdpSocket {
  public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Binds address:port (port 0 picks a free one) and asks for a receive buffer of that size.
    bool open(const std::string& address, std::uint16_t port, int receiveBufferBytes = 4 * 1024 * 1024);
    void close();

    // The bound port, 0 while closed.
    std::uint16_t getLocalPort() const { return localPort_; }

    // Sends one datagram without waiting. False if closed, the send failed or the send buffer was full (counted).
    bool sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> datagram);

    // Waits up to timeoutMs for one datagram; its size, 0 if none came.
    // A datagram longer than the buffer comes back cut to its size, or not at all on Windows.
    std::size_t receive(std::span<std::uint8_t> buffer, UdpEndpoint& sourceEndpoint, int timeoutMs);

    // Datagrams not sent because the send buffer was full.
    std::uint64_t getSendDroppedCount() const { return sendDroppedCount_.load(std::memory_order_relaxed); }

  private:
    std::intptr_t socket_ = -1;
    bool isIpv6_ = false;
    std::uint16_t localPort_ = 0;
    std::atomic<std::uint64_t> sendDroppedCount_{0};
};
