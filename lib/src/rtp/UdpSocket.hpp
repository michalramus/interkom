#pragma once

#include <asio/io_context.hpp>
#include <asio/ip/udp.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

// An IPv4 address and port, both in host byte order.
struct UdpEndpoint {
    std::uint32_t ip = 0;
    std::uint16_t port = 0;

    bool operator==(const UdpEndpoint&) const = default;
};

// A numeric IPv4 address; empty for anything else.
std::optional<UdpEndpoint> resolveEndpoint(const std::string& address, std::uint16_t port);
// Same IP, ports ignored.
bool isSameAddress(const UdpEndpoint& left, const UdpEndpoint& right);
// Same IP and port.
bool isSameEndpoint(const UdpEndpoint& left, const UdpEndpoint& right);
std::uint16_t getEndpointPort(const UdpEndpoint& endpoint);
// "ip:port".
std::string formatEndpoint(const UdpEndpoint& endpoint);
// The endpoint in one word for an atomic; 0 stands for none.
std::uint64_t packEndpoint(const UdpEndpoint& endpoint);
std::optional<UdpEndpoint> unpackEndpoint(std::uint64_t packedEndpoint);

// One bound, non-blocking IPv4 UDP socket.
//
// Threads: one thread opens and closes; one thread may send and one receive, but not during close().
class UdpSocket {
  public:
    UdpSocket() : socket_(ioContext_) {}
    ~UdpSocket() { close(); }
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
    asio::io_context ioContext_;
    asio::ip::udp::socket socket_;
    std::uint16_t localPort_ = 0;
    std::atomic<std::uint64_t> sendDroppedCount_{0};
};
