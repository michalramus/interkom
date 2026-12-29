#include "rtp/ClientRtpSocket.hpp"

#include "ThreadPriority.hpp"

#include <optional>
#include <utility>

ClientRtpSocket::ClientRtpSocket(Callback callback) : callback_(std::move(callback)) {}

ClientRtpSocket::~ClientRtpSocket() { stop(); }

bool ClientRtpSocket::start(const std::string& localAddress, std::uint16_t localPort, const std::string& serverAddress,
                            std::uint16_t serverPort, const RtpReceiveConfig& config) {
    const std::optional<UdpEndpoint> serverEndpoint = resolveEndpoint(serverAddress, serverPort);
    if (receiveThread_.joinable() || !serverEndpoint ||
        !socket_.open(localAddress, localPort, config.receiveBufferBytes)) {
        return false;
    }
    serverEndpoint_ = *serverEndpoint;
    isStopping_ = false;
    receiveThread_ = std::thread([this, config] { runReceiveLoop(config); });
    return true;
}

void ClientRtpSocket::stop() {
    if (!receiveThread_.joinable()) {
        return;
    }
    isStopping_ = true;
    receiveThread_.join();
    socket_.close();
}

void ClientRtpSocket::runReceiveLoop(RtpReceiveConfig config) {
    raiseThreadPriority(config.rtPriorityOffset, config.chunkPeriodNs);
    RtpPacket packet;
    UdpEndpoint sourceEndpoint;
    while (!isStopping_.load(std::memory_order_relaxed)) {
        if (!receiveRtpPacket(socket_, packet, sourceEndpoint)) {
            continue;
        }
        if (isSameEndpoint(sourceEndpoint, serverEndpoint_)) {
            callback_(packet);
        }
    }
}
