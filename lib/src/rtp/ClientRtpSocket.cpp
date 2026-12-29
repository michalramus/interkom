#include "rtp/ClientRtpSocket.hpp"

#include "ThreadPriority.hpp"

#include <optional>
#include <utility>

namespace {

constexpr std::uint32_t kTakeoverPacketCount{8};
constexpr std::chrono::milliseconds kLockedSilence{500};

} // namespace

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
    hasLockedSsrc_ = false;
    candidatePacketCount_ = 0;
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
        if (acceptPacket(packet, sourceEndpoint)) {
            callback_(packet);
        } else {
            foreignPacketCount_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

bool ClientRtpSocket::acceptPacket(RtpPacket& packet, const UdpEndpoint& sourceEndpoint) {
    if (!isSameEndpoint(sourceEndpoint, serverEndpoint_)) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool isOtherStream = hasLockedSsrc_ && packet.ssrc != lockedSsrc_;
    if (isOtherStream && !packet.isTalkspurtStart) {
        candidatePacketCount_ = packet.ssrc == candidateSsrc_ ? candidatePacketCount_ + 1 : 1;
        candidateSsrc_ = packet.ssrc;
        const bool isLockedSilent = now - lastLockedPacketTime_ > kLockedSilence;
        if (candidatePacketCount_ < kTakeoverPacketCount && !isLockedSilent) {
            return false;
        }
    }
    // A new stream always starts a talkspurt, so the jitter buffer resyncs.
    packet.isTalkspurtStart = packet.isTalkspurtStart || !hasLockedSsrc_ || isOtherStream;
    lockedSsrc_ = packet.ssrc;
    hasLockedSsrc_ = true;
    lastLockedPacketTime_ = now;
    candidatePacketCount_ = 0;
    return true;
}
