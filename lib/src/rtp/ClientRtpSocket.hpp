#pragma once

#include "rtp/RtpPacket.hpp"
#include "rtp/UdpSocket.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <thread>

// The client's one UDP socket: sends to the server and receives the server's mix on the same port.
// Takes packets only from the server's IP and port, and follows one SSRC at a time;
// another SSRC takes over with its marker bit, after several packets in a row, or once the first has
// been silent for a while.
//
// Threads: one control thread starts and stops; one thread sends; the callback runs on the receive thread.
class ClientRtpSocket {
  public:
    // Receive thread. packet is valid only for the call; a new stream always comes as a talkspurt start.
    using Callback = std::function<void(const RtpPacket& packet)>;

    explicit ClientRtpSocket(Callback callback);
    ~ClientRtpSocket();
    ClientRtpSocket(const ClientRtpSocket&) = delete;
    ClientRtpSocket& operator=(const ClientRtpSocket&) = delete;

    // Binds localAddress:localPort (port 0 picks a free one) and sends to serverAddress:serverPort.
    bool start(const std::string& localAddress, std::uint16_t localPort, const std::string& serverAddress,
               std::uint16_t serverPort, const RtpReceiveConfig& config = {});
    void stop();

    // The bound port, 0 before start().
    std::uint16_t getLocalPort() const { return socket_.getLocalPort(); }

    // Sends one datagram to the server without waiting; false if not started or the send failed.
    bool send(std::span<const std::uint8_t> packet) { return socket_.sendTo(serverEndpoint_, packet); }

    // Packets dropped because they came from another endpoint or another SSRC.
    std::uint64_t getForeignPacketCount() const { return foreignPacketCount_.load(std::memory_order_relaxed); }

  private:
    void runReceiveLoop(RtpReceiveConfig config);
    // Receive thread. Takes over to a new stream if due; false if the packet is not from the followed one.
    bool acceptPacket(RtpPacket& packet, const UdpEndpoint& sourceEndpoint);

    Callback callback_;
    UdpSocket socket_;
    UdpEndpoint serverEndpoint_;
    std::thread receiveThread_;
    std::atomic<bool> isStopping_{false};
    std::atomic<std::uint64_t> foreignPacketCount_{0};
    // Receive thread only; reset by start() before the thread runs.
    std::uint32_t lockedSsrc_ = 0;
    bool hasLockedSsrc_ = false;
    std::chrono::steady_clock::time_point lastLockedPacketTime_;
    std::uint32_t candidateSsrc_ = 0; // another SSRC seen in a row, not yet taken over
    std::uint32_t candidatePacketCount_ = 0;
};
