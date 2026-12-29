#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>

// A resolved UDP destination, built by RtpDemuxReceiver::resolveEndpoint().
struct UdpEndpoint {
    std::array<std::byte, 128> storage{}; // a sockaddr_in or sockaddr_in6
    std::uint32_t length = 0;
};

// Receiver settings for RtpDemuxReceiver::start().
struct RtpDemuxConfig {
    int receiveBufferBytes = 4 * 1024 * 1024; // the OS may grant less
    int rtPriorityOffset = 10;
    std::uint32_t chunkPeriodNs = 2'666'666; // period for the real-time priority on macOS
};

// One UDP port for many RTP senders, told apart by SSRC, which also sends replies.
//
// Threads: one control thread registers and unregisters; the receive thread
// never allocates, locks or waits. Callbacks run on the receive thread.
class RtpDemuxReceiver {
  public:
    // samples and sourceEndpoint are valid only for the duration of the call.
    // isTalkspurtStart is the RTP marker bit: the sender was silent before this packet.
    // frames is 0 for a keepalive, a packet without payload.
    using Callback = std::function<void(std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                                        bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint)>;

    // Callback with the packet's SSRC first.
    using UnknownSsrcCallback =
        std::function<void(std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples,
                           std::uint16_t frames, bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint)>;

    // maxStreams bounds how many SSRCs can be registered at once.
    explicit RtpDemuxReceiver(std::size_t maxStreams);
    ~RtpDemuxReceiver();
    RtpDemuxReceiver(const RtpDemuxReceiver&) = delete;
    RtpDemuxReceiver& operator=(const RtpDemuxReceiver&) = delete;

    // Binds address:port (port 0 picks a free one) and starts receiving.
    bool start(const std::string& address, std::uint16_t port, const RtpDemuxConfig& config = {});
    void stop();

    // The receive buffer the OS granted, 0 before start().
    int getReceiveBufferBytes() const { return receiveBufferBytes_; }

    // The bound port, 0 before start().
    std::uint16_t getLocalPort() const { return localPort_; }

    // Control thread. False if the SSRC is already registered or all slots are taken.
    bool registerSsrc(std::uint32_t ssrc, Callback callback);

    // Control thread. Once it returns, the callback is not running and never runs again.
    // False if the SSRC is not registered.
    bool unregisterSsrc(std::uint32_t ssrc);

    // Before start() only. Gets the packets whose SSRC nobody registered, instead of counting them as unknown.
    void setUnknownSsrcCallback(UnknownSsrcCallback callback) { unknownSsrcCallback_ = std::move(callback); }

    // Packets dropped because nobody registered their SSRC.
    std::uint64_t getUnknownSsrcCount() const { return unknownSsrcCount_.load(std::memory_order_relaxed); }

    // Packets dropped because they are not valid L16 RTP.
    std::uint64_t getMalformedCount() const { return malformedCount_.load(std::memory_order_relaxed); }

    // Packets not sent because the socket's send buffer was full.
    std::uint64_t getSendDroppedCount() const { return sendDroppedCount_.load(std::memory_order_relaxed); }

    // A numeric address and port as a destination for sendTo(); IPv4 works on an IPv6 socket too.
    static std::optional<UdpEndpoint> resolveEndpoint(const std::string& address, std::uint16_t port);
    // Whether both have the same IP, ports ignored; an IPv4-mapped IPv6 address equals its IPv4 address.
    static bool isSameAddress(const UdpEndpoint& left, const UdpEndpoint& right);
    // Same IP and port.
    static bool isSameEndpoint(const UdpEndpoint& left, const UdpEndpoint& right);
    static std::uint16_t getPort(const UdpEndpoint& endpoint);
    // "ip:port", "[ip6]:port" for IPv6.
    static std::string formatEndpoint(const UdpEndpoint& endpoint);

    // Sends one datagram from the bound port without waiting. False if not started, the send failed
    // or the send buffer was full (counted).
    // Any one thread may call it, but not while stop() runs.
    bool sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> packet);

    struct Slot; // public so the source file can define it

  private:
    void runReceiveLoop();
    void dispatchPacket(std::span<const std::uint8_t> packet, const UdpEndpoint& sourceEndpoint);

    std::unique_ptr<Slot[]> slots_;
    std::size_t slotCount_;
    UnknownSsrcCallback unknownSsrcCallback_;
    std::atomic<std::intptr_t> socket_{-1};
    int receiveBufferBytes_ = 0;
    RtpDemuxConfig config_;
    std::uint16_t localPort_ = 0;
    bool isIpv6Socket_ = false;
    std::thread receiveThread_;
    std::atomic<bool> isStopping_{false};
    // Odd while the receive thread dispatches a packet.
    std::atomic<std::uint64_t> dispatchSequence_{0};
    std::atomic<std::uint64_t> unknownSsrcCount_{0};
    std::atomic<std::uint64_t> malformedCount_{0};
    std::atomic<std::uint64_t> sendDroppedCount_{0};
};
