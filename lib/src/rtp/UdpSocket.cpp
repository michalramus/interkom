#include "rtp/UdpSocket.hpp"

#include <asio/error.hpp>
#include <asio/ip/address_v4.hpp>
#include <asio/socket_base.hpp>

#include <cerrno>
#include <chrono>
#include <iostream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <poll.h>
#endif

namespace {

constexpr std::chrono::milliseconds kPollErrorBackoff{20}; // pause after a failed poll

asio::ip::udp::endpoint toAsioEndpoint(const UdpEndpoint& endpoint) {
    return {asio::ip::address_v4(endpoint.ip), endpoint.port};
}

UdpEndpoint toUdpEndpoint(const asio::ip::udp::endpoint& endpoint) {
    return {endpoint.address().to_v4().to_uint(), endpoint.port()};
}

// Waits up to timeoutMs for a datagram; true if one can be read.
bool isReadable(asio::ip::udp::socket& socket, int timeoutMs) {
#ifdef _WIN32
    WSAPOLLFD pollEntry{socket.native_handle(), POLLRDNORM, 0};
    const int pollResult = ::WSAPoll(&pollEntry, 1, timeoutMs);
    const bool isInterrupted = false;
#else
    pollfd pollEntry{socket.native_handle(), POLLIN, 0};
    const int pollResult = ::poll(&pollEntry, 1, timeoutMs);
    const bool isInterrupted = errno == EINTR;
#endif
    if (pollResult < 0 && !isInterrupted) {
        std::this_thread::sleep_for(kPollErrorBackoff); // avoids a hot spin on a broken socket
    }
    return pollResult > 0;
}

} // namespace

std::optional<UdpEndpoint> resolveEndpoint(const std::string& address, std::uint16_t port) {
    std::error_code error;
    const asio::ip::address_v4 ipAddress = asio::ip::make_address_v4(address, error);
    if (error) {
        return std::nullopt;
    }
    return UdpEndpoint{ipAddress.to_uint(), port};
}

bool isSameAddress(const UdpEndpoint& left, const UdpEndpoint& right) { return left.ip == right.ip; }

bool isSameEndpoint(const UdpEndpoint& left, const UdpEndpoint& right) { return left == right; }

std::uint16_t getEndpointPort(const UdpEndpoint& endpoint) { return endpoint.port; }

std::string formatEndpoint(const UdpEndpoint& endpoint) {
    return asio::ip::address_v4(endpoint.ip).to_string() + ":" + std::to_string(endpoint.port);
}

std::uint64_t packEndpoint(const UdpEndpoint& endpoint) {
    return (std::uint64_t{endpoint.ip} << 16) | endpoint.port;
}

std::optional<UdpEndpoint> unpackEndpoint(std::uint64_t packedEndpoint) {
    if (packedEndpoint == 0) {
        return std::nullopt;
    }
    return UdpEndpoint{static_cast<std::uint32_t>(packedEndpoint >> 16), static_cast<std::uint16_t>(packedEndpoint)};
}

bool UdpSocket::open(const std::string& address, std::uint16_t port, int receiveBufferBytes) {
    std::error_code error;
    const asio::ip::address_v4 bindAddress = asio::ip::make_address_v4(address, error);
    if (error || socket_.is_open()) {
        return false;
    }
    socket_.open(asio::ip::udp::v4(), error);
    if (!error) {
        socket_.bind({bindAddress, port}, error);
    }
    if (!error) {
        socket_.non_blocking(true, error);
    }
    if (error) {
        std::cerr << "udp: cannot bind " << address << ":" << port << "\n";
        close();
        return false;
    }
    const asio::ip::udp::endpoint localEndpoint = socket_.local_endpoint(error);
    if (error) {
        std::cerr << "udp: cannot read local endpoint of " << address << ":" << port << "\n";
        close();
        return false;
    }
    localPort_ = localEndpoint.port();
    socket_.set_option(asio::socket_base::receive_buffer_size(receiveBufferBytes), error);
    if (error) {
        std::cerr << "udp: cannot set receive buffer to " << receiveBufferBytes << " bytes\n";
    }
    asio::socket_base::receive_buffer_size grantedBuffer;
    socket_.get_option(grantedBuffer, error);
    if (error || grantedBuffer.value() < receiveBufferBytes) {
        std::cerr << "udp: receive buffer is " << (error ? 0 : grantedBuffer.value()) << " bytes, wanted "
                  << receiveBufferBytes << "\n";
    }
    return true;
}

void UdpSocket::close() {
    std::error_code error;
    socket_.close(error);
    localPort_ = 0;
}

bool UdpSocket::sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> datagram) {
    if (!socket_.is_open()) {
        return false;
    }
    std::error_code error;
    const std::size_t sentBytes = socket_.send_to(asio::buffer(datagram.data(), datagram.size()),
                                                  toAsioEndpoint(endpoint), 0, error);
    if (error == asio::error::would_block || error == asio::error::no_buffer_space) {
        sendDroppedCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return !error && sentBytes == datagram.size();
}

std::size_t UdpSocket::receive(std::span<std::uint8_t> buffer, UdpEndpoint& sourceEndpoint, int timeoutMs) {
    if (!socket_.is_open() || !isReadable(socket_, timeoutMs)) {
        return 0;
    }
    asio::ip::udp::endpoint senderEndpoint;
    std::error_code error;
    const std::size_t receivedBytes =
        socket_.receive_from(asio::buffer(buffer.data(), buffer.size()), senderEndpoint, 0, error);
    if (error) {
        return 0; // nothing to read after all, an ICMP error reported on UDP, or a too long datagram on Windows
    }
    sourceEndpoint = toUdpEndpoint(senderEndpoint);
    return receivedBytes;
}
