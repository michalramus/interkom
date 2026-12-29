#include "rtp/UdpSocket.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
using SocketLength = int;
#else
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
using SocketLength = socklen_t;
#endif

namespace {

static_assert(sizeof(sockaddr_in6) <= sizeof(UdpEndpoint::storage));

constexpr std::chrono::milliseconds kPollErrorBackoff{20}; // pause after a failed poll

SocketHandle toHandle(std::intptr_t socketValue) { return static_cast<SocketHandle>(socketValue); }

// Starts Winsock once per process; a no-op elsewhere.
bool initSockets() {
#ifdef _WIN32
    static const bool isStarted = [] {
        WSADATA wsaData{};
        return ::WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
    }();
    return isStarted;
#else
    return true;
#endif
}

// Makes sends and receives return at once instead of waiting.
bool setNonBlocking(std::intptr_t socketValue) {
#ifdef _WIN32
    u_long isNonBlocking = 1;
    return ::ioctlsocket(toHandle(socketValue), FIONBIO, &isNonBlocking) == 0;
#else
    const int flags = ::fcntl(toHandle(socketValue), F_GETFL, 0);
    return flags != -1 && ::fcntl(toHandle(socketValue), F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

// Lets an IPv6 socket talk to IPv4 peers as well.
bool clearIpv6Only(std::intptr_t socketValue) {
#ifdef _WIN32
    DWORD isIpv6Only = 0;
#else
    int isIpv6Only = 0;
#endif
    return ::setsockopt(toHandle(socketValue), IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&isIpv6Only),
                        sizeof(isIpv6Only)) == 0;
}

// Asks for a receive buffer; the OS may clamp it, so the granted size is read back.
int setReceiveBuffer(std::intptr_t socketValue, int requestedBytes) {
    ::setsockopt(toHandle(socketValue), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&requestedBytes),
                 sizeof(requestedBytes));
    int grantedBytes = 0;
    SocketLength grantedLength = sizeof(grantedBytes);
    if (::getsockopt(toHandle(socketValue), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&grantedBytes),
                     &grantedLength) != 0) {
        return 0;
    }
    return grantedBytes;
}

// True if the last send failed only because it would have waited or the OS had no buffers.
bool isWouldBlock() {
#ifdef _WIN32
    const int error = ::WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAENOBUFS;
#else
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == ENOBUFS;
#endif
}

// Waits up to timeoutMs for a datagram; true if one can be read.
bool isReadable(std::intptr_t socketValue, int timeoutMs) {
#ifdef _WIN32
    WSAPOLLFD pollEntry{toHandle(socketValue), POLLRDNORM, 0};
    const int pollResult = ::WSAPoll(&pollEntry, 1, timeoutMs);
    const bool isInterrupted = false;
#else
    pollfd pollEntry{toHandle(socketValue), POLLIN, 0};
    const int pollResult = ::poll(&pollEntry, 1, timeoutMs);
    const bool isInterrupted = errno == EINTR;
#endif
    if (pollResult < 0 && !isInterrupted) {
        std::this_thread::sleep_for(kPollErrorBackoff); // avoids a hot spin on a broken socket
    }
    return pollResult > 0;
}

// The numeric address of address:port; passive for binding.
std::optional<UdpEndpoint> resolveAddress(const std::string& address, std::uint16_t port, bool isPassive) {
    if (!initSockets()) {
        return std::nullopt;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV | (isPassive ? AI_PASSIVE : 0);
    addrinfo* resolvedAddresses = nullptr;
    const std::string portText = std::to_string(port);
    if (::getaddrinfo(address.c_str(), portText.c_str(), &hints, &resolvedAddresses) != 0) {
        return std::nullopt;
    }
    UdpEndpoint endpoint;
    const bool isFitting = resolvedAddresses->ai_addrlen <= endpoint.storage.size();
    if (isFitting) {
        std::memcpy(endpoint.storage.data(), resolvedAddresses->ai_addr, resolvedAddresses->ai_addrlen);
        endpoint.length = static_cast<std::uint32_t>(resolvedAddresses->ai_addrlen);
    }
    ::freeaddrinfo(resolvedAddresses);
    return isFitting ? std::optional<UdpEndpoint>{endpoint} : std::nullopt;
}

int getFamily(const UdpEndpoint& endpoint) { return reinterpret_cast<const sockaddr*>(endpoint.storage.data())->sa_family; }

// The same endpoint with an IPv4-mapped IPv6 address turned into plain IPv4.
UdpEndpoint getNormalizedEndpoint(const UdpEndpoint& endpoint) {
    const auto* ipv6Address = reinterpret_cast<const sockaddr_in6*>(endpoint.storage.data());
    if (getFamily(endpoint) != AF_INET6 || !IN6_IS_ADDR_V4MAPPED(&ipv6Address->sin6_addr)) {
        return endpoint;
    }
    sockaddr_in ipv4Address{};
    ipv4Address.sin_family = AF_INET;
    ipv4Address.sin_port = ipv6Address->sin6_port;
    std::memcpy(&ipv4Address.sin_addr, &ipv6Address->sin6_addr.s6_addr[12], 4);
    UdpEndpoint normalizedEndpoint;
    std::memcpy(normalizedEndpoint.storage.data(), &ipv4Address, sizeof(ipv4Address));
    normalizedEndpoint.length = sizeof(ipv4Address);
    return normalizedEndpoint;
}

// The same endpoint with an IPv4 address turned into an IPv4-mapped IPv6 one, for a dual-stack socket.
UdpEndpoint getMappedEndpoint(const UdpEndpoint& endpoint) {
    if (getFamily(endpoint) != AF_INET) {
        return endpoint;
    }
    const auto* ipv4Address = reinterpret_cast<const sockaddr_in*>(endpoint.storage.data());
    sockaddr_in6 mappedAddress{};
    mappedAddress.sin6_family = AF_INET6;
    mappedAddress.sin6_port = ipv4Address->sin_port;
    mappedAddress.sin6_addr.s6_addr[10] = 0xFF;
    mappedAddress.sin6_addr.s6_addr[11] = 0xFF;
    std::memcpy(&mappedAddress.sin6_addr.s6_addr[12], &ipv4Address->sin_addr, 4);
    UdpEndpoint mappedEndpoint;
    std::memcpy(mappedEndpoint.storage.data(), &mappedAddress, sizeof(mappedAddress));
    mappedEndpoint.length = sizeof(mappedAddress);
    return mappedEndpoint;
}

} // namespace

std::optional<UdpEndpoint> resolveEndpoint(const std::string& address, std::uint16_t port) {
    return resolveAddress(address, port, false);
}

bool isSameAddress(const UdpEndpoint& left, const UdpEndpoint& right) {
    const UdpEndpoint normalizedLeft = getNormalizedEndpoint(left);
    const UdpEndpoint normalizedRight = getNormalizedEndpoint(right);
    if (getFamily(normalizedLeft) != getFamily(normalizedRight)) {
        return false;
    }
    if (getFamily(normalizedLeft) == AF_INET) {
        return std::memcmp(&reinterpret_cast<const sockaddr_in*>(normalizedLeft.storage.data())->sin_addr,
                           &reinterpret_cast<const sockaddr_in*>(normalizedRight.storage.data())->sin_addr,
                           sizeof(in_addr)) == 0;
    }
    if (getFamily(normalizedLeft) == AF_INET6) {
        return std::memcmp(&reinterpret_cast<const sockaddr_in6*>(normalizedLeft.storage.data())->sin6_addr,
                           &reinterpret_cast<const sockaddr_in6*>(normalizedRight.storage.data())->sin6_addr,
                           sizeof(in6_addr)) == 0;
    }
    return false;
}

bool isSameEndpoint(const UdpEndpoint& left, const UdpEndpoint& right) {
    return isSameAddress(left, right) && getEndpointPort(left) == getEndpointPort(right);
}

std::uint16_t getEndpointPort(const UdpEndpoint& endpoint) {
    if (getFamily(endpoint) == AF_INET) {
        return ntohs(reinterpret_cast<const sockaddr_in*>(endpoint.storage.data())->sin_port);
    }
    if (getFamily(endpoint) == AF_INET6) {
        return ntohs(reinterpret_cast<const sockaddr_in6*>(endpoint.storage.data())->sin6_port);
    }
    return 0;
}

std::string formatEndpoint(const UdpEndpoint& endpoint) {
    const UdpEndpoint normalizedEndpoint = getNormalizedEndpoint(endpoint);
    std::array<char, NI_MAXHOST> hostText{};
    if (normalizedEndpoint.length == 0 ||
        ::getnameinfo(reinterpret_cast<const sockaddr*>(normalizedEndpoint.storage.data()),
                      static_cast<SocketLength>(normalizedEndpoint.length), hostText.data(),
                      static_cast<SocketLength>(hostText.size()), nullptr, 0, NI_NUMERICHOST) != 0) {
        return "?";
    }
    const std::string portText = ":" + std::to_string(getEndpointPort(normalizedEndpoint));
    return getFamily(normalizedEndpoint) == AF_INET6 ? "[" + std::string(hostText.data()) + "]" + portText
                                                     : std::string(hostText.data()) + portText;
}

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::open(const std::string& address, std::uint16_t port, int receiveBufferBytes) {
    const std::optional<UdpEndpoint> bindEndpoint = resolveAddress(address, port, true);
    if (socket_ != -1 || !bindEndpoint) {
        return false;
    }
    const bool isIpv6 = getFamily(*bindEndpoint) == AF_INET6;
    const auto newSocket = static_cast<std::intptr_t>(::socket(getFamily(*bindEndpoint), SOCK_DGRAM, IPPROTO_UDP));
    sockaddr_storage boundAddress{};
    SocketLength boundLength = sizeof(boundAddress);
    const bool isBound =
        newSocket != -1 && (!isIpv6 || clearIpv6Only(newSocket)) &&
        ::bind(toHandle(newSocket), reinterpret_cast<const sockaddr*>(bindEndpoint->storage.data()),
               static_cast<SocketLength>(bindEndpoint->length)) == 0 &&
        setNonBlocking(newSocket) &&
        ::getsockname(toHandle(newSocket), reinterpret_cast<sockaddr*>(&boundAddress), &boundLength) == 0;
    if (!isBound) {
        std::cerr << "udp: cannot bind " << address << ":" << port << "\n";
        if (newSocket != -1) {
            socket_ = newSocket;
            close();
        }
        return false;
    }
    socket_ = newSocket;
    isIpv6_ = isIpv6;
    UdpEndpoint boundEndpoint;
    std::memcpy(boundEndpoint.storage.data(), &boundAddress, sizeof(sockaddr_in6));
    localPort_ = getEndpointPort(boundEndpoint);
    const int grantedBytes = setReceiveBuffer(newSocket, receiveBufferBytes);
    if (grantedBytes < receiveBufferBytes) {
        std::cerr << "udp: receive buffer is " << grantedBytes << " bytes, wanted " << receiveBufferBytes << "\n";
    }
    return true;
}

void UdpSocket::close() {
    if (socket_ == -1) {
        return;
    }
#ifdef _WIN32
    ::closesocket(toHandle(socket_));
#else
    ::close(toHandle(socket_));
#endif
    socket_ = -1;
    localPort_ = 0;
}

bool UdpSocket::sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> datagram) {
    if (socket_ == -1) {
        return false;
    }
    const UdpEndpoint destination = isIpv6_ ? getMappedEndpoint(endpoint) : endpoint;
    const auto sentBytes =
        ::sendto(toHandle(socket_), reinterpret_cast<const char*>(datagram.data()), static_cast<int>(datagram.size()),
                 0, reinterpret_cast<const sockaddr*>(destination.storage.data()),
                 static_cast<SocketLength>(destination.length));
    if (sentBytes < 0 && isWouldBlock()) {
        sendDroppedCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return sentBytes == static_cast<decltype(sentBytes)>(datagram.size());
}

std::size_t UdpSocket::receive(std::span<std::uint8_t> buffer, UdpEndpoint& sourceEndpoint, int timeoutMs) {
    if (socket_ == -1 || !isReadable(socket_, timeoutMs)) {
        return 0;
    }
    sockaddr_storage sourceAddress{};
    SocketLength sourceLength = sizeof(sourceAddress);
    const auto receivedBytes = ::recvfrom(toHandle(socket_), reinterpret_cast<char*>(buffer.data()),
                                          static_cast<int>(buffer.size()), 0,
                                          reinterpret_cast<sockaddr*>(&sourceAddress), &sourceLength);
    if (receivedBytes <= 0) {
        return 0; // nothing to read after all, or an ICMP error reported on UDP
    }
    UdpEndpoint receivedEndpoint;
    std::memcpy(receivedEndpoint.storage.data(), &sourceAddress,
                std::min<std::size_t>(static_cast<std::size_t>(sourceLength), receivedEndpoint.storage.size()));
    receivedEndpoint.length = static_cast<std::uint32_t>(sourceLength);
    sourceEndpoint = getNormalizedEndpoint(receivedEndpoint);
    return static_cast<std::size_t>(receivedBytes);
}
