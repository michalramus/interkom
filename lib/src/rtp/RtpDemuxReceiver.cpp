#include "rtp/RtpDemuxReceiver.hpp"

#include "ThreadPriority.hpp"

#include <utility>

RtpDemuxReceiver::RtpDemuxReceiver(std::size_t maxStreams)
    : slots_(std::make_unique<Slot[]>(maxStreams)), slotCount_(maxStreams) {}

RtpDemuxReceiver::~RtpDemuxReceiver() { stop(); }

bool RtpDemuxReceiver::start(const std::string& address, std::uint16_t port, const RtpReceiveConfig& config) {
    if (receiveThread_.joinable() || !socket_.open(address, port, config.receiveBufferBytes)) {
        return false;
    }
    isStopping_ = false;
    receiveThread_ = std::thread([this, config] { runReceiveLoop(config); });
    return true;
}

void RtpDemuxReceiver::stop() {
    if (!receiveThread_.joinable()) {
        return;
    }
    isStopping_ = true;
    receiveThread_.join();
    socket_.close();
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
        const std::uint64_t seenSequence = dispatchSequence_.load(std::memory_order_seq_cst);
        while (seenSequence % 2 == 1 && dispatchSequence_.load(std::memory_order_seq_cst) == seenSequence) {
            std::this_thread::yield();
        }
        slot.callback = nullptr;
        return true;
    }
    return false;
}

void RtpDemuxReceiver::runReceiveLoop(RtpReceiveConfig config) {
    raiseThreadPriority(config.rtPriorityOffset, config.chunkPeriodNs);
    RtpPacket packet;
    UdpEndpoint sourceEndpoint;
    while (!isStopping_.load(std::memory_order_relaxed)) {
        if (receiveRtpPacket(socket_, packet, sourceEndpoint)) {
            dispatchPacket(packet, sourceEndpoint);
        }
    }
}

void RtpDemuxReceiver::dispatchPacket(const RtpPacket& packet, const UdpEndpoint& sourceEndpoint) {
    dispatchSequence_.fetch_add(1, std::memory_order_seq_cst);
    bool isKnown = false;
    for (std::size_t slotIndex = 0; slotIndex < slotCount_ && !isKnown; ++slotIndex) {
        Slot& slot = slots_[slotIndex];
        if (slot.isActive.load(std::memory_order_seq_cst) && slot.ssrc.load(std::memory_order_relaxed) == packet.ssrc) {
            slot.callback(packet, sourceEndpoint);
            isKnown = true;
        }
    }
    dispatchSequence_.fetch_add(1, std::memory_order_seq_cst);
    if (!isKnown) {
        unknownSsrcCount_.fetch_add(1, std::memory_order_relaxed);
    }
}
