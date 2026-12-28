#include "rtp/RtpDemuxReceiver.hpp"

#include "ThreadPriority.hpp"

#include <cerrno>
#include <cstring>
#include <chrono>
#include <iostream>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
using SocketLength = int;
#else
#include <netdb.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
using SocketLength = socklen_t;
#endif

namespace {

constexpr std::size_t kRtpHeaderBytes{12};
constexpr std::size_t kMaxDatagramBytes{2048};
constexpr int kReceivePollMs{20}; // how often the receive loop checks for stop
constexpr std::chrono::milliseconds kPollErrorBackoff{20}; // pause after a failed poll

SocketHandle toHandle(std::intptr_t socketValue) { return static_cast<SocketHandle>(socketValue); }

void closeSocket(std::intptr_t socketValue) {
#ifdef _WIN32
    ::closesocket(toHandle(socketValue));
#else
    ::close(toHandle(socketValue));
#endif
}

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

// Waits up to kReceivePollMs for a datagram; true if one can be read.
bool isReadable(std::intptr_t socketValue) {
#ifdef _WIN32
    WSAPOLLFD pollEntry{toHandle(socketValue), POLLRDNORM, 0};
    const int pollResult = ::WSAPoll(&pollEntry, 1, kReceivePollMs);
    const bool isInterrupted = false;
#else
    pollfd pollEntry{toHandle(socketValue), POLLIN, 0};
    const int pollResult = ::poll(&pollEntry, 1, kReceivePollMs);
    const bool isInterrupted = errno == EINTR;
#endif
    if (pollResult < 0 && !isInterrupted) {
        std::this_thread::sleep_for(kPollErrorBackoff); // avoids a hot spin on a broken socket
    }
    return pollResult > 0;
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

// Lets an IPv6 socket talk to IPv4 peers as well.
bool clearIpv6Only(std::intptr_t socketValue) {
#ifdef _WIN32
    DWORD isIpv6Only = 0;
    return ::setsockopt(toHandle(socketValue), IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&isIpv6Only),
                        sizeof(isIpv6Only)) == 0;
#else
    int isIpv6Only = 0;
    return ::setsockopt(toHandle(socketValue), IPPROTO_IPV6, IPV6_V6ONLY, &isIpv6Only, sizeof(isIpv6Only)) == 0;
#endif
}

std::uint16_t readBigEndian16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

std::uint32_t readBigEndian32(const std::uint8_t* bytes) {
    return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) | (std::uint32_t{bytes[2]} << 8) |
           std::uint32_t{bytes[3]};
}

// The L16 payload of an RTP packet; empty optional when the packet is malformed.
std::optional<std::span<const std::uint8_t>> getPayload(std::span<const std::uint8_t> packet) {
    if (packet.size() < kRtpHeaderBytes || (packet[0] >> 6) != 2) {
        return std::nullopt;
    }
    std::size_t payloadStart = kRtpHeaderBytes + std::size_t{4} * (packet[0] & 0x0F);
    if ((packet[0] & 0x10) != 0) {
        if (packet.size() < payloadStart + 4) {
            return std::nullopt;
        }
        payloadStart += 4 + std::size_t{4} * readBigEndian16(&packet[payloadStart + 2]);
    }
    std::size_t payloadEnd = packet.size();
    if ((packet[0] & 0x20) != 0) {
        std::size_t paddingBytes = packet.back();
        payloadEnd = paddingBytes <= payloadEnd ? payloadEnd - paddingBytes : 0;
    }
    if (payloadEnd < payloadStart || (payloadEnd - payloadStart) % 2 != 0) {
        return std::nullopt;
    }
    return packet.subspan(payloadStart, payloadEnd - payloadStart);
}

} // namespace

// One registered SSRC. Only the control thread writes ssrc and callback, while isActive is false.
struct RtpDemuxReceiver::Slot {
    std::atomic<bool> isActive{false};
    std::atomic<std::uint32_t> ssrc{0};
    Callback callback;
};

RtpDemuxReceiver::RtpDemuxReceiver(std::size_t maxStreams)
    : slots_(std::make_unique<Slot[]>(maxStreams)), slotCount_(maxStreams) {}

RtpDemuxReceiver::~RtpDemuxReceiver() { stop(); }

bool RtpDemuxReceiver::start(const std::string& address, std::uint16_t port, const RtpDemuxConfig& config) {
    if (socket_ != -1 || !initSockets()) {
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV | AI_PASSIVE;
    addrinfo* bindAddresses = nullptr;
    std::string portText = std::to_string(port);
    if (::getaddrinfo(address.c_str(), portText.c_str(), &hints, &bindAddresses) != 0) {
        std::cerr << "rtp demux: bad bind address " << address << "\n";
        return false;
    }
    auto newSocket =
        static_cast<std::intptr_t>(::socket(bindAddresses->ai_family, bindAddresses->ai_socktype, IPPROTO_UDP));
    bool isIpv6 = bindAddresses->ai_family == AF_INET6;
    bool isBound = newSocket != -1 && (!isIpv6 || clearIpv6Only(newSocket)) &&
                   ::bind(toHandle(newSocket), bindAddresses->ai_addr,
                          static_cast<SocketLength>(bindAddresses->ai_addrlen)) == 0 &&
                   setNonBlocking(newSocket);
    ::freeaddrinfo(bindAddresses);
    sockaddr_storage boundAddress{};
    SocketLength boundLength = sizeof(boundAddress);
    if (!isBound ||
        ::getsockname(toHandle(newSocket), reinterpret_cast<sockaddr*>(&boundAddress), &boundLength) != 0) {
        std::cerr << "rtp demux: cannot bind " << address << ":" << port << "\n";
        if (newSocket != -1) {
            closeSocket(newSocket);
        }
        return false;
    }
    localPort_ = boundAddress.ss_family == AF_INET6
                     ? ntohs(reinterpret_cast<sockaddr_in6*>(&boundAddress)->sin6_port)
                     : ntohs(reinterpret_cast<sockaddr_in*>(&boundAddress)->sin_port);
    socket_ = newSocket;
    isIpv6Socket_ = isIpv6;
    config_ = config;
    receiveBufferBytes_ = setReceiveBuffer(newSocket, config.receiveBufferBytes);
    if (receiveBufferBytes_ < config.receiveBufferBytes) {
        std::cerr << "rtp demux: receive buffer is " << receiveBufferBytes_ << " bytes, wanted "
                  << config.receiveBufferBytes << "\n";
    }
    isStopping_ = false;
    receiveThread_ = std::thread([this] { runReceiveLoop(); });
    return true;
}

void RtpDemuxReceiver::stop() {
    if (socket_ == -1) {
        return;
    }
    isStopping_ = true;
    receiveThread_.join();
    closeSocket(socket_);
    socket_ = -1;
    localPort_ = 0;
    receiveBufferBytes_ = 0;
}

bool RtpDemuxReceiver::registerSsrc(std::uint32_t ssrc, Callback callback) {
    Slot* freeSlot = nullptr;
    for (std::size_t slotIndex = 0; slotIndex < slotCount_; ++slotIndex) {
        Slot& slot = slots_[slotIndex];
        if (!slot.isActive.load(std::memory_order_relaxed)) {
            freeSlot = freeSlot == nullptr ? &slot : freeSlot;
        } else if (slot.ssrc.load(std::memory_order_relaxed) == ssrc) {
            return false;
        }
    }
    if (freeSlot == nullptr) {
        return false;
    }
    freeSlot->callback = std::move(callback);
    freeSlot->ssrc.store(ssrc, std::memory_order_relaxed);
    freeSlot->isActive.store(true, std::memory_order_release);
    return true;
}

bool RtpDemuxReceiver::unregisterSsrc(std::uint32_t ssrc) {
    for (std::size_t slotIndex = 0; slotIndex < slotCount_; ++slotIndex) {
        Slot& slot = slots_[slotIndex];
        if (!slot.isActive.load(std::memory_order_relaxed) || slot.ssrc.load(std::memory_order_relaxed) != ssrc) {
            continue;
        }
        slot.isActive.store(false, std::memory_order_seq_cst);
        // A dispatch that saw the slot active is still running while the sequence stays odd.
        std::uint64_t seenSequence = dispatchSequence_.load(std::memory_order_seq_cst);
        while (seenSequence % 2 == 1 && dispatchSequence_.load(std::memory_order_seq_cst) == seenSequence) {
            std::this_thread::yield();
        }
        slot.callback = nullptr;
        return true;
    }
    return false;
}

std::optional<UdpEndpoint> RtpDemuxReceiver::resolveEndpoint(const std::string& address, std::uint16_t port) {
    if (!initSockets()) {
        return std::nullopt;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    addrinfo* resolvedAddresses = nullptr;
    std::string portText = std::to_string(port);
    if (::getaddrinfo(address.c_str(), portText.c_str(), &hints, &resolvedAddresses) != 0) {
        return std::nullopt;
    }
    UdpEndpoint endpoint;
    bool isFitting = resolvedAddresses->ai_addrlen <= endpoint.storage.size();
    if (isFitting) {
        std::memcpy(endpoint.storage.data(), resolvedAddresses->ai_addr, resolvedAddresses->ai_addrlen);
        endpoint.length = static_cast<std::uint32_t>(resolvedAddresses->ai_addrlen);
    }
    ::freeaddrinfo(resolvedAddresses);
    return isFitting ? std::optional<UdpEndpoint>{endpoint} : std::nullopt;
}

bool RtpDemuxReceiver::sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> packet) {
    std::intptr_t socketValue = socket_.load();
    if (socketValue == -1) {
        return false;
    }
    const auto* destination = reinterpret_cast<const sockaddr*>(endpoint.storage.data());
    auto destinationLength = static_cast<SocketLength>(endpoint.length);
    sockaddr_in6 mappedDestination{};
    if (isIpv6Socket_ && destination->sa_family == AF_INET) {
        const auto* ipv4Destination = reinterpret_cast<const sockaddr_in*>(destination);
        mappedDestination.sin6_family = AF_INET6;
        mappedDestination.sin6_port = ipv4Destination->sin_port;
        mappedDestination.sin6_addr.s6_addr[10] = 0xFF;
        mappedDestination.sin6_addr.s6_addr[11] = 0xFF;
        std::memcpy(&mappedDestination.sin6_addr.s6_addr[12], &ipv4Destination->sin_addr, 4);
        destination = reinterpret_cast<const sockaddr*>(&mappedDestination);
        destinationLength = sizeof(mappedDestination);
    }
    auto sentBytes = ::sendto(toHandle(socketValue), reinterpret_cast<const char*>(packet.data()),
                              static_cast<int>(packet.size()), 0, destination, destinationLength);
    if (sentBytes < 0 && isWouldBlock()) {
        sendDroppedCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return sentBytes == static_cast<decltype(sentBytes)>(packet.size());
}

void RtpDemuxReceiver::runReceiveLoop() {
    raiseThreadPriority(config_.rtPriorityOffset, config_.chunkPeriodNs);
    // One byte over the limit tells a datagram that fills it from one that fits.
    std::array<std::uint8_t, kMaxDatagramBytes + 1> datagram{};
    while (!isStopping_.load(std::memory_order_relaxed)) {
        if (!isReadable(socket_)) {
            continue; // timeout: check for stop
        }
        auto receivedBytes = ::recv(toHandle(socket_), reinterpret_cast<char*>(datagram.data()),
                                    static_cast<int>(datagram.size()), 0);
        if (receivedBytes <= 0) {
#ifdef _WIN32
            if (receivedBytes < 0 && ::WSAGetLastError() == WSAEMSGSIZE) {
                malformedCount_.fetch_add(1, std::memory_order_relaxed); // Winsock fails oversized datagrams
            }
#endif
            continue; // nothing to read after all, or an ICMP error reported on UDP
        }
        if (static_cast<std::size_t>(receivedBytes) > kMaxDatagramBytes) {
            malformedCount_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        dispatchPacket(std::span<const std::uint8_t>(datagram.data(), static_cast<std::size_t>(receivedBytes)));
    }
}

void RtpDemuxReceiver::dispatchPacket(std::span<const std::uint8_t> packet) {
    std::optional<std::span<const std::uint8_t>> payload = getPayload(packet);
    if (!payload) {
        malformedCount_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::array<std::int16_t, kMaxDatagramBytes / 2> samples{};
    auto frames = static_cast<std::uint16_t>(payload->size() / 2);
    for (std::size_t frameIndex = 0; frameIndex < frames; ++frameIndex) {
        samples[frameIndex] = static_cast<std::int16_t>(readBigEndian16(&(*payload)[frameIndex * 2]));
    }
    const bool isTalkspurtStart = (packet[1] & 0x80) != 0;
    std::uint32_t timestamp = readBigEndian32(&packet[4]);
    std::uint32_t ssrc = readBigEndian32(&packet[8]);

    dispatchSequence_.fetch_add(1, std::memory_order_seq_cst);
    bool isKnown = false;
    for (std::size_t slotIndex = 0; slotIndex < slotCount_ && !isKnown; ++slotIndex) {
        Slot& slot = slots_[slotIndex];
        if (slot.isActive.load(std::memory_order_seq_cst) && slot.ssrc.load(std::memory_order_relaxed) == ssrc) {
            slot.callback(timestamp, samples.data(), frames, isTalkspurtStart);
            isKnown = true;
        }
    }
    dispatchSequence_.fetch_add(1, std::memory_order_seq_cst);
    if (!isKnown) {
        unknownSsrcCount_.fetch_add(1, std::memory_order_relaxed);
    }
}
