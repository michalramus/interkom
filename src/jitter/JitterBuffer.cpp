#include "jitter/JitterBuffer.hpp"

#include "audio/AudioConfig.hpp"
#include "Converters.hpp"
#include "Input.hpp"
#include "jitter/Playout.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <ostream>
#include <span>

namespace {

// Min-heap order: the earliest timestamp on top.
bool isLaterChunk(const Chunk& a, const Chunk& b) {
    return isBefore(b.timestamp, a.timestamp);
}

} // namespace

// narrowed() asserts that validate() already checked every value.
JitterBuffer::JitterBuffer(const AudioConfig& audio, const JitterConfig& config)
    : Input(audio.framesPerChunk), inboxChunks_(narrowed<std::uint16_t>(config.inboxChunks)),
      storeChunks_(narrowed<std::uint16_t>(config.storeChunks)), resyncChunks_(config.resyncChunks),
      growLateEvents_(config.growLateEvents), growLateRunChunks_(config.growLateRunChunks),
      growWindowPulls_(narrowed<std::uint32_t>(getPullCountForMs(config.growWindowMs, audio))),
      shrinkHoldPulls_(narrowed<std::uint32_t>(getPullCountForMs(config.shrinkHoldMs, audio))),
      shrinkMarginChunks_(config.shrinkMarginChunks),
      shrinkAllowedLost_(config.shrinkAllowedLost), smoothingPulls_(std::max<std::uint32_t>(1, config.depthSmoothingPulls)),
      deadbandSamples_(config.adjustDeadbandSamples), adjustEveryPulls_(config.adjustEveryPulls),
      levelCount_(narrowed<std::uint32_t>(config.depthLevelsChunks.size())), startLevel_(config.startLevel),
      inbox_(inboxChunks_ + 1U), consumeSamples_(frames()), level_(config.startLevel) {
    assert(audio.framesPerChunk <= kMaxFrames && "framesPerChunk exceeds Chunk::samples");
    assert(audio.framesPerChunk != 0 && "accept() divides by framesPerChunk");
    assert(levelCount_ >= 1 && levelCount_ <= kMaxDepthLevels && startLevel_ < levelCount_);
    for (std::uint32_t i = 0; i < levelCount_; ++i) {
        levels_[i] = narrowed<std::uint16_t>(config.depthLevelsChunks[i]);
    }
    store_.reserve(storeChunks_);
    presentSlots_.resize(storeChunks_);
    holeDips_.resize(storeChunks_ + 1U);
    targetChunks_.store(getTargetChunks(), std::memory_order_relaxed);
}

void JitterBuffer::add(std::uint32_t timestamp, const std::int16_t* packetSamples, std::uint16_t packetFrames) {
    const std::uint16_t writeIndex = inboxWriteIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex = static_cast<std::uint16_t>((writeIndex + 1U) % inbox_.size());
    if (nextWriteIndex == inboxReadIndex_.load(std::memory_order_acquire)) {
        droppedCount_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Chunk& inboxChunk = inbox_[writeIndex];
    inboxChunk.timestamp = timestamp;
    const std::uint16_t copiedFrames = std::min(packetFrames, this->frames());
    std::copy_n(packetSamples, copiedFrames, inboxChunk.samples.begin());
    std::fill(inboxChunk.samples.begin() + copiedFrames, inboxChunk.samples.begin() + this->frames(),
              std::int32_t{0});
    inboxWriteIndex_.store(nextWriteIndex, std::memory_order_release);
}

JitterBuffer::Stats JitterBuffer::getStats() const {
    constexpr auto relaxedOrder = std::memory_order_relaxed;
    return {.received = receivedCount_.load(relaxedOrder),
            .late = lateCount_.load(relaxedOrder),
            .concealed = concealedCount_.load(relaxedOrder),
            .dropped = droppedCount_.load(relaxedOrder),
            .grows = growCount_.load(relaxedOrder),
            .shrinks = shrinkCount_.load(relaxedOrder),
            .depth = depthChunks_.load(relaxedOrder),
            .smoothedDepthSamples = smoothedDepthStat_.load(relaxedOrder),
            .targetDepthChunks = targetChunks_.load(relaxedOrder),
            .repeats = repeatCount_.load(relaxedOrder),
            .skips = skipCount_.load(relaxedOrder),
            .insertedSilenceSlots = insertedCount_.load(relaxedOrder),
            .minDepthLastWindow = minDepthLastWindowStat_.load(relaxedOrder),
            .lostLastWindow = lostLastWindowStat_.load(relaxedOrder),
            .longestLateRun = longestLateRunStat_.load(relaxedOrder)};
}

std::ostream& operator<<(std::ostream& outStream, const JitterBuffer::Stats& jitterStats) {
    return outStream << "rx " << jitterStats.received << ", late " << jitterStats.late << ", concealed "
                     << jitterStats.concealed << ", dropped " << jitterStats.dropped << ", grows "
                     << jitterStats.grows << ", shrinks " << jitterStats.shrinks << ", depth " << jitterStats.depth
                     << ", smoothed " << jitterStats.smoothedDepthSamples << ", target "
                     << jitterStats.targetDepthChunks << ", repeats " << jitterStats.repeats << ", skips "
                     << jitterStats.skips << ", inserted " << jitterStats.insertedSilenceSlots
                     << ", minDepth " << jitterStats.minDepthLastWindow << ", lost "
                     << jitterStats.lostLastWindow << ", lateRun " << jitterStats.longestLateRun; // TEMP
}

std::uint32_t JitterBuffer::getTargetChunks() const {
    return levels_[level_];
}

std::uint32_t JitterBuffer::getDepthSamples() {
    // Mark the queued slots counted from the cursor's, then count the marks up to the first hole.
    std::fill(presentSlots_.begin(), presentSlots_.end(), std::uint8_t{0});
    const std::int32_t chunkFrames = frames();
    for (const Chunk& chunk : store_) {
        const std::int32_t aheadSamples = computeDistance(getSlotTimestamp(), chunk.timestamp);
        if (aheadSamples >= 0 && aheadSamples % chunkFrames == 0 &&
            static_cast<std::size_t>(aheadSamples / chunkFrames) < presentSlots_.size()) {
            presentSlots_[static_cast<std::size_t>(aheadSamples / chunkFrames)] = 1;
        }
    }
    const auto runChunks = static_cast<std::int64_t>(
        std::find(presentSlots_.begin(), presentSlots_.end(), std::uint8_t{0}) - presentSlots_.begin());
    depthRunChunks_ = static_cast<std::uint32_t>(runChunks);
    const std::int64_t depthSamples = runChunks * chunkFrames - cursorOffset_;
    return depthSamples > 0 ? static_cast<std::uint32_t>(depthSamples) : 0;
}

std::uint32_t JitterBuffer::getSlotTimestamp() const {
    return cursorTimestamp_ - cursorOffset_;
}

const Chunk* JitterBuffer::getNextChunk(bool isDue) const {
    // The store holds nothing before the cursor's slot, so the next chunk is the first or the second one.
    const Chunk* nextChunk = nullptr;
    if (!store_.empty()) {
        if (!isDue) {
            nextChunk = &store_[0];
        } else if (store_.size() == 2) {
            nextChunk = &store_[1];
        } else if (store_.size() > 2) {
            // In a min-heap the second earliest is one of the root's children.
            nextChunk = isLaterChunk(store_[1], store_[2]) ? &store_[2] : &store_[1];
        }
    }
    return nextChunk != nullptr && nextChunk->timestamp == getSlotTimestamp() + this->frames() ? nextChunk : nullptr;
}

void JitterBuffer::setConsume(std::uint16_t newConsumeSamples) {
    const std::uint16_t lowestSamples = std::max<std::uint16_t>(1, static_cast<std::uint16_t>(frames() - 1U));
    const bool isValid = newConsumeSamples >= lowestSamples && newConsumeSamples <= frames() + 1U;
    assert(isValid && "consumeSamples_ must be in [max(1, frames - 1), frames + 1]");
    consumeSamples_ = isValid ? newConsumeSamples : frames();
}

void JitterBuffer::advance(std::uint16_t advanceSamples) {
    cursorTimestamp_ += advanceSamples;
    cursorOffset_ = static_cast<std::uint16_t>((cursorOffset_ + advanceSamples) % this->frames());
}

bool JitterBuffer::pushChunk(const Chunk& chunk) {
    const auto isSame = [&](const Chunk& queued) { return queued.timestamp == chunk.timestamp; };
    if (std::any_of(store_.begin(), store_.end(), isSame)) {
        return false;
    }
    if (store_.size() >= storeChunks_) {
        droppedCount_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    store_.push_back(chunk); // reserved: no allocation
    std::push_heap(store_.begin(), store_.end(), isLaterChunk);
    return true;
}

void JitterBuffer::popChunk() {
    std::pop_heap(store_.begin(), store_.end(), isLaterChunk);
    store_.pop_back();
}

const std::int32_t* JitterBuffer::produce() {
    drain();
    const std::uint16_t chunkFrames = this->frames();
    if (!streamStarted_) {
        return silenceChunk_.data();
    }

    if (insertPulls_ > 0) {
        // After a grow: the cursor waits while packets keep coming. This is not a lost slot.
        --insertPulls_;
        insertedCount_.fetch_add(1, std::memory_order_relaxed);
        smoothedDepthSamples_ = getDepthSamples();
        publish();
        return silenceChunk_.data();
    }
    const std::int32_t* outSamples = silenceChunk_.data();
    const bool isDue = !store_.empty() && store_[0].timestamp == getSlotTimestamp();
    const Chunk* firstChunk = isDue ? &store_[0] : nullptr;
    // Needed only when the cursor is not on a chunk start.
    // Both pointers are read before the pops below, which move the heap.
    const Chunk* secondChunk = cursorOffset_ + consumeSamples_ > chunkFrames ? getNextChunk(isDue) : nullptr;
    if (firstChunk != nullptr || secondChunk != nullptr) {
        // A whole aligned chunk is the output as it is.
        const bool isDirect = consumeSamples_ == chunkFrames;
        const std::span<std::int32_t> inSamples{isDirect ? outChunk_.data() : timeline_.data(), consumeSamples_};
        gather(firstChunk != nullptr ? firstChunk->samples.data() : nullptr,
               secondChunk != nullptr ? secondChunk->samples.data() : nullptr, chunkFrames, cursorOffset_,
               inSamples);
        if (!isDirect) {
            assemble(inSamples, std::span<std::int32_t>{outChunk_.data(), chunkFrames});
        }
        outSamples = outChunk_.data();
    }
    // How many slots the cursor finishes in this pull: 0, 1 or 2.
    const unsigned endOffset = cursorOffset_ + consumeSamples_;
    const unsigned finishedSlots = endOffset / chunkFrames;
    // A slot is real only when all of it came from its own packet.
    const bool isWhole = slotIntact_ && isDue;
    if (isDue) {
        if (endOffset >= chunkFrames) {
            popChunk(); // this chunk is used up
        }
        streamPlaying_ = true;
        missingSlots_ = 0;
    }
    for (unsigned i = 0; i < finishedSlots; ++i) {
        if (!finish(i == 0 ? isWhole : secondChunk != nullptr)) {
            return silenceChunk_.data(); // the stream stopped
        }
    }
    // Is the part of the new slot played so far all from its own packet?
    slotIntact_ = endOffset < chunkFrames ? isWhole
                  : (endOffset == chunkFrames || endOffset == 2U * chunkFrames) ? true
                                                                                : secondChunk != nullptr;
    // The next chunk is used up too when this pull read all of it.
    if (cursorOffset_ + consumeSamples_ >= 2U * chunkFrames && !store_.empty() &&
        store_[0].timestamp == getSlotTimestamp() + chunkFrames) {
        popChunk();
    }
    advance(consumeSamples_);
    if (consumeSamples_ != chunkFrames) {
        (consumeSamples_ < chunkFrames ? repeatCount_ : skipCount_).fetch_add(1, std::memory_order_relaxed);
    }
    updatePolicy();
    publish();
    return outSamples;
}

bool JitterBuffer::finish(bool isReal) {
    HoleDip& holeDip = holeDips_[finishedSlots_ % holeDips_.size()];
    if (holeDip.slot == finishedSlots_) {
        if (isReal) {
            minDepthSamples_ = std::min(minDepthSamples_, holeDip.minDepthSamples); // the packet came in time: a real dip
        }
        holeDip.slot = std::numeric_limits<std::uint64_t>::max();
    }
    ++finishedSlots_;
    playedHistory_ = (playedHistory_ << 1U) | (isReal ? 1U : 0U);
    if (isReal) {
        streamPlaying_ = true;
        missingSlots_ = 0;
    }
    if (!streamPlaying_) {
        return true; // silence before the first real slot is not a loss
    }
    if (!isReal) {
        concealedCount_.fetch_add(1, std::memory_order_relaxed);
        ++lostInWindow_;
        if (++missingSlots_ >= resyncChunks_) {
            // The sender stopped, so go idle.
            restart();
            return false;
        }
    }
    return true;
}

void JitterBuffer::updatePolicy() {
    const std::uint32_t depthSamples = getDepthSamples();
    const std::uint32_t chunkFrames = frames();
    if (!isSmoothedSeeded_ || !streamPlaying_) {
        smoothedDepthSamples_ = depthSamples; // the average starts at the first D
        isSmoothedSeeded_ = true;
    } else {
        smoothedDepthSamples_ += (static_cast<double>(depthSamples) - smoothedDepthSamples_) / smoothingPulls_;
    }
    if (!streamPlaying_) {
        restartShrinkWindow(); // waiting for the first real slot: nothing to judge yet
        return;
    }

    // Grow: too many late events in one window.
    if (lateEventsInWindow_ > growLateEvents_ && level_ + 1 < levelCount_) {
        growLevel(depthSamples);
        return;
    }
    if (++pullsInGrowWindow_ >= growWindowPulls_) {
        restartGrowWindow();
    }

    // Shrink: D stayed high enough for the whole window to cover the lower level plus the margin,
    // and not too many slots were lost. D counts across holes here; a hole's dip counts once its slot played.
    const std::int64_t queuedSamples = static_cast<std::int64_t>(store_.size()) * chunkFrames - cursorOffset_;
    minDepthSamples_ = std::min(minDepthSamples_, static_cast<std::uint32_t>(std::max<std::int64_t>(queuedSamples, 0)));
    if (depthRunChunks_ < store_.size()) {
        noteHoleDip(finishedSlots_ + depthRunChunks_, depthSamples);
    }
    if (++pullsInShrinkWindow_ >= shrinkHoldPulls_) {
        minDepthLastWindowStat_.store(minDepthSamples_, std::memory_order_relaxed); // TEMP
        lostLastWindowStat_.store(lostInWindow_, std::memory_order_relaxed);        // TEMP
        if (level_ > 0 && lostInWindow_ <= shrinkAllowedLost_) {
            const std::uint32_t needChunks = getTargetChunks() - levels_[level_ - 1] + shrinkMarginChunks_;
            if (minDepthSamples_ >= needChunks * chunkFrames) {
                --level_;
                shrinkCount_.fetch_add(1, std::memory_order_relaxed);
                restartGrowWindow();
            }
        }
        restartShrinkWindow();
    }

    // Drift: steer the average toward T by one sample at a time.
    if (pullsSinceAdjust_ < std::numeric_limits<std::uint32_t>::max()) {
        ++pullsSinceAdjust_;
    }
    if (consumePinned_) {
        return;
    }
    consumeSamples_ = chunkFrames;
    const double errorSamples = smoothedDepthSamples_ - static_cast<double>(getTargetChunks()) * chunkFrames;
    if (depthSamples == 0 || std::abs(errorSamples) <= deadbandSamples_ || pullsSinceAdjust_ < adjustEveryPulls_) {
        return;
    }
    if (errorSamples > 0) {
        consumeSamples_ = static_cast<std::uint16_t>(chunkFrames + 1U);
        smoothedDepthSamples_ -= 1; // the skip lowers D by one
    } else if (chunkFrames > 1) {
        consumeSamples_ = static_cast<std::uint16_t>(chunkFrames - 1U);
        smoothedDepthSamples_ += 1;
    } else {
        return;
    }
    pullsSinceAdjust_ = 0;
}

void JitterBuffer::growLevel(std::uint32_t depthSamples) {
    ++level_;
    growCount_.fetch_add(1, std::memory_order_relaxed);
    restartGrowWindow();
    restartShrinkWindow();
    // Silence until the queue is T deep; the cursor waits while packets keep coming.
    const std::uint32_t wantedSamples = getTargetChunks() * frames();
    insertPulls_ = wantedSamples > depthSamples ? (wantedSamples - depthSamples + frames() - 1U) / frames() : 0;
    smoothedDepthSamples_ = depthSamples;
}

void JitterBuffer::restartGrowWindow() {
    longestLateRunStat_.store(longestLateRunInWindow_, std::memory_order_relaxed); // TEMP
    pullsInGrowWindow_ = 0;
    lateEventsInWindow_ = 0;
    longestLateRunInWindow_ = 0;
}

void JitterBuffer::recordLate(std::uint32_t slotTimestamp) {
    lateCount_.fetch_add(1, std::memory_order_relaxed);
    const bool isNextSlot = lateRunLength_ > 0 && slotTimestamp - lastLateTimestamp_ == frames();
    if (isNextSlot) {
        ++lateRunLength_;
        if ((lateRunLength_ - 1) % growLateRunChunks_ == 0) {
            ++lateEventsInWindow_; // a long run counts again every growLateRunChunks slots
        }
    } else {
        ++lateEventsInWindow_;
        lateRunLength_ = 1;
    }
    lastLateTimestamp_ = slotTimestamp;
    longestLateRunInWindow_ = std::max(longestLateRunInWindow_, lateRunLength_);
}

void JitterBuffer::noteHoleDip(std::uint64_t holeSlot, std::uint32_t depthSamples) {
    HoleDip& holeDip = holeDips_[holeSlot % holeDips_.size()];
    if (holeDip.slot != holeSlot) {
        holeDip = {.slot = holeSlot, .minDepthSamples = depthSamples};
    } else {
        holeDip.minDepthSamples = std::min(holeDip.minDepthSamples, depthSamples);
    }
}

void JitterBuffer::restartShrinkWindow() {
    pullsInShrinkWindow_ = 0;
    lostInWindow_ = 0;
    minDepthSamples_ = std::numeric_limits<std::uint32_t>::max();
}

void JitterBuffer::publish() {
    constexpr auto relaxedOrder = std::memory_order_relaxed;
    depthChunks_.store(static_cast<std::uint16_t>(store_.size()), relaxedOrder);
    smoothedDepthStat_.store(static_cast<std::uint32_t>(std::lround(smoothedDepthSamples_)), relaxedOrder);
    targetChunks_.store(static_cast<std::uint16_t>(getTargetChunks()), relaxedOrder);
}

void JitterBuffer::drain() {
    // Throw away packets behind the cursor first.
    // accept() relies on it: a packet behind the cursor is never a queued one.
    while (streamStarted_ && !store_.empty() && isBefore(store_[0].timestamp, getSlotTimestamp())) {
        popChunk();
    }
    std::uint16_t readIndex = inboxReadIndex_.load(std::memory_order_relaxed);
    while (readIndex != inboxWriteIndex_.load(std::memory_order_acquire)) {
        accept(inbox_[readIndex]);
        readIndex = static_cast<std::uint16_t>((readIndex + 1U) % inbox_.size());
        inboxReadIndex_.store(readIndex, std::memory_order_release);
    }
    if (streamAnchoring_) {
        anchor();
    }
}

// Starts playing from the newest packet minus T, and throws away everything older.
void JitterBuffer::anchor() {
    streamAnchoring_ = false;
    slotIntact_ = true;
    cursorTimestamp_ = newestTimestamp_ - getTargetChunks() * this->frames();
    cursorOffset_ = 0;
    while (!store_.empty() && isBefore(store_[0].timestamp, getSlotTimestamp())) {
        popChunk();
    }
}

void JitterBuffer::accept(const Chunk& chunk) {
    receivedCount_.fetch_add(1, std::memory_order_relaxed);
    const std::int32_t chunkFrames = this->frames();
    // int64, because the distance can be 2^31.
    const std::int64_t resyncSamples = std::int64_t{resyncChunks_} * chunkFrames;

    // A packet far from the stream means the sender restarted, so a new stream begins.
    if (streamStarted_) {
        const std::uint32_t streamTimestamp = streamAnchoring_ ? newestTimestamp_ : cursorTimestamp_;
        if (std::abs(std::int64_t{computeDistance(streamTimestamp, chunk.timestamp)}) > resyncSamples) {
            restart();
        }
    }
    if (!streamStarted_) {
        streamStarted_ = true;
        streamAnchoring_ = true;
        newestTimestamp_ = chunk.timestamp;
    }
    if (streamAnchoring_) {
        // Only collect packets now, anchor() places the cursor afterwards.
        if (isBefore(newestTimestamp_, chunk.timestamp)) {
            // Throw away queued packets that would end up too far behind the new one.
            // int64, because the sum can pass 2^31.
            const std::int64_t stepSamples = computeDistance(newestTimestamp_, chunk.timestamp);
            while (!store_.empty() &&
                   computeDistance(store_[0].timestamp, newestTimestamp_) + stepSamples > resyncSamples) {
                popChunk();
            }
            newestTimestamp_ = chunk.timestamp;
        }
        if (store_.size() >= storeChunks_) {
            popChunk(); // when full the earliest goes, it would be thrown away anyway
        }
        pushChunk(chunk);
        return;
    }

    const std::int32_t aheadSamples = computeDistance(getSlotTimestamp(), chunk.timestamp);
    if (aheadSamples >= 0) {
        if (pushChunk(chunk) && aheadSamples == 0 && cursorOffset_ > 0) {
            // It is the cursor's own slot, whose start already played as silence.
            recordLate(chunk.timestamp);
        }
        return;
    }
    // The packet's slot is behind the cursor, and was already played.
    // int64 again, to avoid overflow; the result fits uint32.
    const auto chunksBehind =
        static_cast<std::uint32_t>((-std::int64_t{aheadSamples} + chunkFrames - 1) / chunkFrames);
    if (chunksBehind <= kHistory && ((playedHistory_ >> (chunksBehind - 1)) & 1U) != 0) {
        return; // a duplicate of a slot that played real audio
    }
    recordLate(chunk.timestamp);
}

void JitterBuffer::restart() {
    store_.clear();
    streamStarted_ = false;
    streamPlaying_ = false;
    playedHistory_ = 0;
    missingSlots_ = 0;
    insertPulls_ = 0;
    slotIntact_ = true;
    level_ = startLevel_;
    lateRunLength_ = 0;
    restartGrowWindow();
    finishedSlots_ = 0;
    std::fill(holeDips_.begin(), holeDips_.end(), HoleDip{});
    pullsSinceAdjust_ = 0;
    smoothedDepthSamples_ = 0;
    isSmoothedSeeded_ = false;
    restartShrinkWindow();
    if (!consumePinned_) {
        consumeSamples_ = frames();
    }
    // Stats show the idle state: nothing queued and T at start.
    publish();
}
