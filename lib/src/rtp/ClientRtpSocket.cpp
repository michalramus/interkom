#include "rtp/ClientRtpSocket.hpp"

#include <utility>

namespace {

constexpr std::uint32_t kTakeoverPacketCount{8};
constexpr std::chrono::milliseconds kLockedSilence{500};

} // namespace

ClientRtpSocket::ClientRtpSocket(Callback callback) : callback_(std::move(callback)), receiver_(0) {
    receiver_.setUnknownSsrcCallback([this](std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples,
                                            std::uint16_t frames, bool isTalkspurtStart,
                                            const UdpEndpoint& sourceEndpoint) {
        receivePacket(ssrc, timestamp, samples, frames, isTalkspurtStart, sourceEndpoint);
    });
}

ClientRtpSocket::~ClientRtpSocket() { stop(); }

bool ClientRtpSocket::start(const std::string& localAddress, std::uint16_t localPort, const std::string& serverAddress,
                            std::uint16_t serverPort, const RtpDemuxConfig& config) {
    std::optional<UdpEndpoint> serverEndpoint = RtpDemuxReceiver::resolveEndpoint(serverAddress, serverPort);
    if (!serverEndpoint) {
        return false;
    }
    serverEndpoint_ = *serverEndpoint;
    hasLockedSsrc_ = false;
    candidatePacketCount_ = 0;
    return receiver_.start(localAddress, localPort, config);
}

void ClientRtpSocket::stop() { receiver_.stop(); }

std::uint16_t ClientRtpSocket::getLocalPort() const { return receiver_.getLocalPort(); }

bool ClientRtpSocket::send(std::span<const std::uint8_t> packet) { return receiver_.sendTo(serverEndpoint_, packet); }

void ClientRtpSocket::receivePacket(std::uint32_t ssrc, std::uint32_t timestamp, const std::int16_t* samples,
                                    std::uint16_t frames, bool isTalkspurtStart, const UdpEndpoint& sourceEndpoint) {
    if (!RtpDemuxReceiver::isSameEndpoint(sourceEndpoint, serverEndpoint_)) {
        foreignPacketCount_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool isOtherStream = hasLockedSsrc_ && ssrc != lockedSsrc_;
    if (isOtherStream && !isTalkspurtStart) {
        candidatePacketCount_ = ssrc == candidateSsrc_ ? candidatePacketCount_ + 1 : 1;
        candidateSsrc_ = ssrc;
        const bool isLockedSilent = now - lastLockedPacketTime_ > kLockedSilence;
        if (candidatePacketCount_ < kTakeoverPacketCount && !isLockedSilent) {
            foreignPacketCount_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    // A new stream always starts a talkspurt, so the jitter buffer resyncs.
    const bool isNewStream = !hasLockedSsrc_ || isOtherStream;
    lockedSsrc_ = ssrc;
    hasLockedSsrc_ = true;
    lastLockedPacketTime_ = now;
    candidatePacketCount_ = 0;
    callback_(timestamp, samples, frames, isTalkspurtStart || isNewStream);
}
