#pragma once

#include "rtp/RtpPacket.hpp"
#include "rtp/UdpSocket.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <thread>

// The server's one UDP port for many RTP senders, told apart by SSRC; it also sends the replies.
//
// Threads: one control thread starts, stops, registers and unregisters; the receive thread
// never allocates, locks or waits. Callbacks run on the receive thread.
class RtpDemuxReceiver {
  public:
    // packet and sourceEndpoint are valid only for the duration of the call.
    using Callback = std::function<void(const RtpPacket& packet, const UdpEndpoint& sourceEndpoint)>;

    // maxStreams bounds how many SSRCs can be registered at once.
    explicit RtpDemuxReceiver(std::size_t maxStreams);
    ~RtpDemuxReceiver();
    RtpDemuxReceiver(const RtpDemuxReceiver&) = delete;
    RtpDemuxReceiver& operator=(const RtpDemuxReceiver&) = delete;

    // Binds address:port (port 0 picks a free one) and starts receiving.
    bool start(const std::string& address, std::uint16_t port, const RtpReceiveConfig& config = {});
    void stop();

    // The bound port, 0 before start().
    std::uint16_t getLocalPort() const { return socket_.getLocalPort(); }

    // False if the SSRC is already registered or all slots are taken.
    bool registerSsrc(std::uint32_t ssrc, Callback callback);

    // Once it returns, the callback is not running and never runs again.
    // False if the SSRC is not registered.
    bool unregisterSsrc(std::uint32_t ssrc);

    // Packets dropped because nobody registered their SSRC.
    std::uint64_t getUnknownSsrcCount() const { return unknownSsrcCount_.load(std::memory_order_relaxed); }

    // Sends one datagram from the bound port without waiting; see UdpSocket::sendTo().
    bool sendTo(const UdpEndpoint& endpoint, std::span<const std::uint8_t> packet) {
        return socket_.sendTo(endpoint, packet);
    }

    // Packets not sent because the socket's send buffer was full.
    std::uint64_t getSendDroppedCount() const { return socket_.getSendDroppedCount(); }

  private:
    // One registered SSRC. The control thread writes ssrc and callback only while isActive is false.
    struct Slot {
        std::atomic<bool> isActive{false};
        std::atomic<std::uint32_t> ssrc{0};
        Callback callback;
    };

    void runReceiveLoop(RtpReceiveConfig config);
    void dispatchPacket(const RtpPacket& packet, const UdpEndpoint& sourceEndpoint);

    std::unique_ptr<Slot[]> slots_;
    std::size_t slotCount_;
    UdpSocket socket_;
    std::thread receiveThread_;
    std::atomic<bool> isStopping_{false};
    // Odd while the receive thread dispatches a packet.
    std::atomic<std::uint64_t> dispatchSequence_{0};
    std::atomic<std::uint64_t> unknownSsrcCount_{0};
};
