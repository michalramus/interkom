#pragma once

#include "rtp/RtpDemuxReceiver.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

// The client's one UDP socket: sends to the server and receives the server's mix on the same port.
// Takes packets only from the server's IP and port, and follows one SSRC at a time;
// another SSRC takes over with its marker bit, after several packets in a row, or once the first has
// been silent for a while.
//
// Threads: one control thread starts and stops; one thread sends; the callback runs on the receive thread.
class ClientRtpSocket {
  public:
    // Receive thread. samples are valid only for the call; frames is 0 for a keepalive.
    using Callback = std::function<void(std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                                        bool isTalkspurtStart)>;

    explicit ClientRtpSocket(Callback callback);
    ~ClientRtpSocket();
    ClientRtpSocket(const ClientRtpSocket&) = delete;
    ClientRtpSocket& operator=(const ClientRtpSocket&) = delete;

    // Binds localAddress:localPort (port 0 picks a free one) and sends to serverAddress:serverPort.
    bool start(const std::string& localAddress, std::uint16_t localPort, const std::string& serverAddress,
               std::uint16_t serverPort, const RtpDemuxConfig& config = {});
    void stop();

    // The bound port, 0 before start().
    std::uint16_t getLocalPort() const;

    // Sends one datagram to the server without waiting; false if not started or the send failed.
    bool send(std::span<const std::uint8_t> packet);

    // Packets dropped because they came from another endpoint or another SSRC.
    std::uint64_t getForeignPacketCount() const { return foreignPacketCount_.load(std::memory_order_relaxed); }

  private:
    // Receive thread.
    void receivePacket(std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples, std::uint16_t frames,
                       bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint);

    Callback callback_;
    RtpDemuxReceiver receiver_;
    UdpEndpoint serverEndpoint_;
    std::atomic<std::uint64_t> foreignPacketCount_{0};
    // Receive thread only; reset by start() before the thread runs.
    std::uint32_t lockedSsrc_ = 0;
    bool hasLockedSsrc_ = false;
    std::chrono::steady_clock::time_point lastLockedPacketTime_;
    std::uint32_t candidateSsrc_ = 0; // another SSRC seen in a row, not yet taken over
    std::uint32_t candidatePacketCount_ = 0;
};
