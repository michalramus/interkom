#include "rtp/ClientRtpSocket.hpp"

#include <utility>

ClientRtpSocket::ClientRtpSocket(Callback callback) : callback_(std::move(callback)), receiver_(0) {
    receiver_.setUnknownSsrcCallback([this](std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples,
                                            std::uint16_t frames, bool isTalkspurtStart,
                                            const UdpEndpoint& sourceEndpoint) {
        receivePacket(ssrc, timestamp, samples, frames, isTalkspurtStart, sourceEndpoint);
    });
}

ClientRtpSocket::~ClientRtpSocket() { stop(); }

bool ClientRtpSocket::start(const std::string& localAddress, std::uint16_t localPort, const std::string& serverAddress,
                            std::uint16_t serverPort) {
    std::optional<UdpEndpoint> serverEndpoint = RtpDemuxReceiver::resolveEndpoint(serverAddress, serverPort);
    if (!serverEndpoint) {
        return false;
    }
    serverEndpoint_ = *serverEndpoint;
    hasLockedSsrc_ = false;
    return receiver_.start(localAddress, localPort);
}

void ClientRtpSocket::stop() { receiver_.stop(); }

std::uint16_t ClientRtpSocket::getLocalPort() const { return receiver_.getLocalPort(); }

bool ClientRtpSocket::send(std::span<const std::uint8_t> packet) { return receiver_.sendTo(serverEndpoint_, packet); }

void ClientRtpSocket::receivePacket(std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples,
                                    std::uint16_t frames, bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint) {
    const bool isOtherStream = hasLockedSsrc_ && ssrc != lockedSsrc_;
    if (!RtpDemuxReceiver::isSameEndpoint(sourceEndpoint, serverEndpoint_) || (isOtherStream && !isTalkspurtStart)) {
        foreignPacketCount_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // A new stream always starts a talkspurt, so the jitter buffer resyncs.
    const bool isNewStream = !hasLockedSsrc_ || isOtherStream;
    lockedSsrc_ = ssrc;
    hasLockedSsrc_ = true;
    callback_(timestamp, samples, frames, isTalkspurtStart || isNewStream);
}
