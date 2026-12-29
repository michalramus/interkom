#pragma once

#include "rtp/RtpPacket.hpp"
#include "rtp/UdpSocket.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <thread>

// The client's one UDP socket: sends to the server and receives the server's mix on the same port.
// Takes packets only from the server's IP and port, whatever their SSRC.
//
// Threads: one control thread starts and stops; one thread sends; the callback runs on the receive thread.
class ClientRtpSocket {
  public:
    // Receive thread. packet is valid only for the call; the marker bit is passed on.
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

  private:
    void runReceiveLoop(RtpReceiveConfig config);

    Callback callback_;
    UdpSocket socket_;
    UdpEndpoint serverEndpoint_;
    std::thread receiveThread_;
    std::atomic<bool> isStopping_{false};
};
