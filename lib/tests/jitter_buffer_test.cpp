// Jitter buffer behaviour, driven one pull at a time. Chunks are 4 frames so
// the arithmetic stays readable; packet n carries the value (n + 1) * 100.
// A buffer with depth T plays packet n at pull n + T when packets arrive one per pull.

#include "audio/AudioConfig.hpp"
#include "check.hpp"
#include "Input.hpp"
#include "jitter/JitterBuffer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

// Friend of JitterBuffer: pins consumeSamples_, which the regulator then leaves alone.
struct JitterBufferTestAccess {
    static void setConsume(JitterBuffer& jb, std::uint16_t samples) {
        jb.consumePinned_ = true;
        jb.setConsume(samples);
    }
    static std::uint32_t getDepthSamples(JitterBuffer& jb) {
        return jb.getDepthSamples();
    }
    static std::uint32_t getSpanChunks(JitterBuffer& jb) {
        jb.getDepthSamples();
        return jb.depthSpanChunks_;
    }
    static std::uint32_t getSlot(const JitterBuffer& jb) {
        return jb.getSlotTimestamp();
    }
    static void setLevel(JitterBuffer& jb, std::uint32_t level) {
        jb.level_ = level;
    }
    static std::uint16_t getOffset(const JitterBuffer& jb) {
        return jb.cursorOffset_;
    }
};

namespace {

constexpr std::uint16_t kFrames = 4;
const AudioConfig kAudio{.sampleRate = 16000, .framesPerChunk = kFrames}; // one pull is 0.25 ms

using Samples = std::array<std::int32_t, kFrames>; // what pull() plays

constexpr std::int32_t getValue(std::uint32_t n) {
    return static_cast<std::int32_t>((n + 1) * 100);
}

constexpr Samples getChunkOf(std::int32_t value) {
    return {value, value, value, value};
}

constexpr Samples kSilence{};

// Small windows: grow 100 ms (400 pulls), shrink 200 ms (800 pulls), smoothing 400 pulls.
// The deadband is under the 4-sample chunk.
JitterConfig makeConfig(std::vector<std::uint32_t> levels = {4}, std::uint32_t startLevel = 0) {
    JitterConfig c;
    c.depthLevelsChunks = std::move(levels);
    c.startLevel = startLevel;
    c.inboxChunks = 16;
    c.storeChunks = 16;
    c.resyncChunks = 20;
    c.growLateEvents = 3;
    c.growLateRunChunks = 20;
    c.shrinkAllowedLost = 2;
    c.shrinkMarginChunks = 1;
    c.growWindowMs = 100;
    c.shrinkHoldMs = 200;
    c.depthSmoothingPulls = 400;
    c.adjustDeadbandSamples = 2;
    return c;
}

// A buffer, the packets sent to it and the tick count.
struct Rig {
    explicit Rig(const JitterConfig& config, std::uint32_t baseTimestamp = 0) : jb(kAudio, config), base(baseTimestamp) {}

    void send(std::uint32_t n, bool isTalkspurtStart = false) {
        std::array<std::int16_t, kFrames> data{};
        data.fill(static_cast<std::int16_t>(getValue(n)));
        jb.add(base + n * kFrames, data.data(), kFrames, isTalkspurtStart);
    }

    Samples pull() {
        const std::int32_t* out = jb.pull(tick++);
        Samples samples{};
        std::copy_n(out, kFrames, samples.begin());
        return samples;
    }

    JitterBuffer jb;
    std::uint32_t base;
    std::uint64_t tick = 0;
};

// One packet per pull, sent just before it: packet n plays at pull n + T.
void playInOrder(Rig& rig, std::uint32_t from, std::uint32_t to) {
    for (std::uint32_t n = from; n < to; ++n) {
        rig.send(n);
        rig.pull();
    }
}

void inOrder() {
    Rig rig{makeConfig()};
    for (std::uint32_t k = 0; k < 20; ++k) {
        rig.send(k);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(k - 4))));
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.received == 20 && stats.late == 0 && stats.concealed == 0 && stats.dropped == 0);
    CHECK(stats.depth == 4 && stats.targetDepthChunks == 4);
    CHECK(stats.repeats == 0 && stats.skips == 0);
}

void reordered() {
    Rig rig{makeConfig()};
    // 0, 1, 3, 2, 4, 5, ...
    const std::uint32_t order[] = {0, 1, 3, 2, 4, 5, 6, 7, 8, 9, 10, 11};
    std::uint32_t k = 0;
    for (const std::uint32_t n : order) {
        rig.send(n);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(k - 4))));
        ++k;
    }
    CHECK(rig.jb.getStats().late == 0 && rig.jb.getStats().concealed == 0);
}

void lossPlaysSilence() {
    Rig rig{makeConfig()};
    for (std::uint32_t k = 0; k < 20; ++k) {
        if (k != 6) {
            rig.send(k); // packet 6 is lost
        }
        const Samples out = rig.pull();
        CHECK(out == (k < 4 || k == 10 ? kSilence : getChunkOf(getValue(k - 4))));
    }
    CHECK(rig.jb.getStats().concealed == 1);
    CHECK(rig.jb.getStats().late == 0);
}

void lateIsDiscardedAndCounted() {
    Rig rig{makeConfig()};
    for (std::uint32_t k = 0; k < 20; ++k) {
        if (k != 6) {
            rig.send(k);
        }
        if (k == 11) {
            rig.send(6); // after its slot played at pull 10
        }
        const Samples out = rig.pull();
        CHECK(out == (k < 4 || k == 10 ? kSilence : getChunkOf(getValue(k - 4))));
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.late == 1 && stats.concealed == 1);
}

void duplicatesAreIgnored() {
    Rig rig{makeConfig()};
    for (std::uint32_t k = 0; k < 20; ++k) {
        rig.send(k);
        if (k == 5) {
            rig.send(5); // still queued
        }
        if (k == 9) {
            rig.send(2); // already played
        }
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(k - 4))));
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.received == 22 && stats.late == 0 && stats.concealed == 0 && stats.depth == 4);
}

void farPacketRestartsTheStream() {
    Rig rig{makeConfig()};
    playInOrder(rig, 0, 10);
    // 100 chunks away is beyond resyncChunks (20): a new stream, anchored at T behind it.
    for (std::uint32_t k = 0; k < 8; ++k) {
        rig.send(100 + k);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(100 + k - 4))));
    }
    CHECK(rig.jb.getStats().concealed == 0);
}

void idleSenderRestarts() {
    Rig rig{makeConfig()};
    playInOrder(rig, 0, 10);
    // Nothing more arrives: resyncChunks (20) concealed slots in a row, then idle.
    for (std::uint32_t k = 0; k < 80; ++k) {
        rig.pull();
    }
    CHECK(rig.jb.getStats().concealed == 20);
    // The sender comes back near the old position: a new stream anyway.
    for (std::uint32_t k = 0; k < 8; ++k) {
        rig.send(30 + k);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(30 + k - 4))));
    }
    CHECK(rig.jb.getStats().concealed == 20);
}

JitterConfig makeTalkspurtConfig() {
    JitterConfig c = makeConfig({2, 4, 10}, 0);
    c.resyncChunks = 200;
    return c;
}

// A stream at level 1, then no packets for gapChunks pulls, then packet gapChunks + 30.
// Returns the stats right after that packet was pulled once.
JitterBuffer::Stats playGapThenPacket(Rig& rig, std::uint32_t gapChunks, bool isTalkspurtStart) {
    playInOrder(rig, 0, 30);
    JitterBufferTestAccess::setLevel(rig.jb, 1);
    for (std::uint32_t k = 0; k < gapChunks; ++k) {
        rig.pull();
    }
    rig.send(30 + gapChunks, isTalkspurtStart);
    rig.pull();
    return rig.jb.getStats();
}

// Silence before a marked packet is a pause, not a loss, and the level stays.
void markedPacketAfterGapIsNotALoss() {
    Rig rig{makeTalkspurtConfig()};
    JitterBuffer::Stats stats = playGapThenPacket(rig, 112, true);
    CHECK(stats.concealed == 0 && stats.targetDepthChunks == 4);
    for (std::uint32_t k = 1; k < 8; ++k) {
        rig.send(142 + k);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(142 + k - 4))));
    }
    stats = rig.jb.getStats();
    CHECK(stats.concealed == 0 && stats.targetDepthChunks == 4);
}

// A gap of resyncChunks or more idles the buffer; a marked packet still keeps the level.
void markedPacketAfterIdleKeepsTheLevel() {
    Rig rig{makeTalkspurtConfig()};
    const JitterBuffer::Stats stats = playGapThenPacket(rig, 250, true);
    CHECK(stats.concealed == 0 && stats.targetDepthChunks == 4);
}

// Without the marker a gap is a loss, and an idle stream starts again at the start level.
void unmarkedGapBehavesAsBefore() {
    Rig lostRig{makeTalkspurtConfig()};
    CHECK(playGapThenPacket(lostRig, 112, false).concealed > 100);
    Rig idleRig{makeTalkspurtConfig()};
    const JitterBuffer::Stats idleStats = playGapThenPacket(idleRig, 250, false);
    CHECK(idleStats.concealed == 200 && idleStats.targetDepthChunks == 2);
}

// A copy of the marked first packet arriving after one real loss is not a new talkspurt.
void duplicateMarkedPacketKeepsTheLoss() {
    Rig rig{makeTalkspurtConfig()};
    rig.send(0, true);
    rig.pull();
    for (std::uint32_t k = 1; k < 18; ++k) {
        if (k != 15) {
            rig.send(k);
        }
        rig.pull();
    }
    CHECK(rig.jb.getStats().concealed == 1);
    rig.send(0, true);
    rig.send(18);
    CHECK(rig.pull() == getChunkOf(getValue(16)));
    CHECK(rig.jb.getStats().concealed == 1);
}

// A marked packet reordered behind its successor must not throw the successor away.
void reorderedMarkedPacketKeepsTheSuccessor() {
    Rig rig{makeTalkspurtConfig()};
    for (std::uint32_t k = 0; k < 15; ++k) {
        rig.send(k);
        rig.pull();
    }
    for (std::uint32_t k = 15; k < 18; ++k) {
        rig.pull(); // 15, 16 and 17 never arrive
    }
    rig.send(19);
    rig.send(18, true);
    rig.pull();
    rig.pull();
    CHECK(rig.pull() == getChunkOf(getValue(18)));
    CHECK(rig.pull() == getChunkOf(getValue(19)));
}

// A marked packet from before the idle gap does not restore the level or the loss count.
void staleMarkedPacketAfterIdleDoesNothing() {
    Rig rig{makeTalkspurtConfig()};
    playInOrder(rig, 0, 30);
    JitterBufferTestAccess::setLevel(rig.jb, 1);
    for (std::uint32_t k = 0; k < 250; ++k) {
        rig.pull();
    }
    rig.send(5, true);
    rig.pull();
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.concealed == 200 && stats.targetDepthChunks == 2);
}

void startupBacklogIsAnchored() {
    Rig rig{makeConfig()};
    for (std::uint32_t n = 0; n < 10; ++n) {
        rig.send(n);
    }
    // Newest is 9, T is 4: playing starts at packet 5, older ones are thrown away.
    for (std::uint32_t k = 0; k < 4; ++k) {
        CHECK(rig.pull() == getChunkOf(getValue(5 + k)));
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.received == 10 && stats.concealed == 0 && stats.late == 0);
    CHECK(stats.depth == 1); // 9 is the last one left
}

void depthStopsAtTheFirstHole() {
    Rig rig{makeConfig({8})};
    for (std::uint32_t n = 0; n < 10; ++n) {
        if (n != 7) {
            rig.send(n);
        }
    }
    // Anchored at 9 - 8 = 1; after one pull the cursor is at 2 and the run 2..6 is 5 chunks, the rest lies behind the hole.
    rig.pull();
    CHECK(JitterBufferTestAccess::getDepthSamples(rig.jb) == 5 * kFrames);
    CHECK(rig.jb.getStats().depth == 7);
}

void inboxFullDropsPackets() {
    Rig rig{makeConfig()}; // inbox of 16
    for (std::uint32_t n = 0; n < 20; ++n) {
        rig.send(n);
    }
    CHECK(rig.jb.getStats().dropped == 4);
    rig.pull();
    CHECK(rig.jb.getStats().received == 16);
}

void storeFullDropsNewPackets() {
    JitterConfig c = makeConfig();
    c.storeChunks = 8;
    c.inboxChunks = 64;
    Rig rig{c};
    playInOrder(rig, 0, 10); // 4 queued
    for (std::uint32_t n = 10; n < 20; ++n) {
        rig.send(n);
    }
    rig.pull();
    // Room for 4 more: the other 6 are dropped.
    CHECK(rig.jb.getStats().dropped == 6);
    CHECK(rig.jb.getStats().depth <= 8);
}

void consumeOneMoreAndOneFewerSamples() {
    JitterConfig c = makeConfig({8});
    Rig rig{c};
    for (std::uint32_t n = 0; n < 16; ++n) {
        rig.send(n);
    }
    // Anchored at 15 - 8 = 7. Consuming 5 samples skips one: [v7 v7 v7 v7 v8] -> v7 v7 v7 v8.
    JitterBufferTestAccess::setConsume(rig.jb, kFrames + 1);
    CHECK(rig.pull() == (Samples{getValue(7), getValue(7), getValue(7), getValue(8)}));
    CHECK(JitterBufferTestAccess::getOffset(rig.jb) == 1);
    CHECK(rig.jb.getStats().skips == 1);
    // Four more such pulls: 5 * 5 = 25 samples = 6 chunks and one sample.
    for (int i = 0; i < 4; ++i) {
        rig.pull();
    }
    CHECK(JitterBufferTestAccess::getOffset(rig.jb) == 1 && rig.jb.getStats().concealed == 0);
    CHECK(JitterBufferTestAccess::getSlot(rig.jb) == 13 * kFrames);
    // Consuming 3 samples repeats one: [v13 v13 v13] -> v13 v13 v13 v13 (offset 1 is inside chunk 13).
    JitterBufferTestAccess::setConsume(rig.jb, kFrames - 1);
    CHECK(rig.pull() == getChunkOf(getValue(13)));
    CHECK(JitterBufferTestAccess::getOffset(rig.jb) == 0);
    CHECK(rig.jb.getStats().repeats == 1);
    CHECK(rig.jb.getStats().concealed == 0);
}

void concurrentAddAndPull() {
    constexpr std::uint32_t kPackets = 2000;
    JitterConfig c = makeConfig();
    c.inboxChunks = kMaxInboxChunks; // nothing is dropped at the inbox
    c.storeChunks = 64;
    c.resyncChunks = 200;
    JitterBuffer jb{kAudio, c};
    std::atomic<bool> isDone{false};
    std::thread adder{[&] {
        for (std::uint32_t n = 0; n < kPackets; ++n) {
            const std::array<std::int16_t, kFrames> data{static_cast<std::int16_t>(n + 1), static_cast<std::int16_t>(n + 1),
                                                         static_cast<std::int16_t>(n + 1), static_cast<std::int16_t>(n + 1)};
            jb.add(n * kFrames, data.data(), kFrames);
            if (n % 4 == 0) {
                std::this_thread::yield();
            }
        }
        isDone.store(true);
    }};
    std::uint64_t tick = 0;
    std::int32_t lastValue = 0;
    const auto check = [&] {
        const std::int32_t* out = jb.pull(tick++);
        for (std::size_t i = 0; i < kFrames; ++i) {
            // In-order packets: samples are silence or never go back, also across repeats and skips.
            if (out[i] != 0) {
                CHECK(out[i] >= lastValue && out[i] <= static_cast<std::int32_t>(kPackets));
                lastValue = out[i];
            }
        }
        (void)jb.getStats();
    };
    while (!isDone.load()) {
        check();
    }
    adder.join();
    for (int i = 0; i < 10; ++i) {
        check();
    }
    CHECK(jb.getStats().received == kPackets);
}

// Packets 20, 22, 24, 26, 28 arrive 4 pulls late, after their slots (n + 2) started: 5 separate late events.
void growsAfterTooManyLateEvents() {
    Rig rig{makeConfig({2, 6}, 0)};
    for (std::uint32_t k = 0; k < 60; ++k) {
        const bool isHeld = k >= 20 && k <= 28 && k % 2 == 0;
        if (!isHeld) {
            rig.send(k);
        }
        if (k >= 24 && k <= 32 && k % 2 == 0) {
            rig.send(k - 4);
        }
        rig.pull();
        if (k == 10) {
            CHECK(rig.jb.getStats().grows == 0);
        }
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.late >= 4);
    CHECK(stats.grows == 1 && stats.shrinks == 0 && stats.targetDepthChunks == 6);
    CHECK(stats.insertedSilenceSlots > 0);
    // The inserted silence filled the queue up to the new T.
    const std::uint32_t depth = JitterBufferTestAccess::getDepthSamples(rig.jb);
    CHECK(depth + kFrames >= 6 * kFrames && depth <= 6 * kFrames + kFrames);
}

void doesNotGrowWithFewLateEvents() {
    Rig rig{makeConfig({2, 6}, 0)};
    for (std::uint32_t k = 0; k < 60; ++k) {
        const bool isHeld = k >= 20 && k <= 24 && k % 2 == 0;
        if (!isHeld) {
            rig.send(k);
        }
        if (k >= 24 && k <= 28 && k % 2 == 0) {
            rig.send(k - 4); // only 3 late events: not more than growLateEvents
        }
        rig.pull();
    }
    CHECK(rig.jb.getStats().late == 3);
    CHECK(rig.jb.getStats().grows == 0);
}

// Packets arriving `delay` pulls late at T = 2 are `delay - 2` chunks behind the cursor.
// Late events of about 5 chunks at T = 2 need T = 2 + 5 = 7 and so level 10: one jump over levels 3 and 4.
void growsSeveralLevelsAtOnce() {
    Rig rig{makeConfig({2, 3, 4, 10, 40}, 0)};
    for (std::uint32_t k = 0; k < 80; ++k) {
        const bool isHeld = k >= 20 && k <= 26 && k % 2 == 0;
        if (!isHeld) {
            rig.send(k);
        }
        if (k >= 27 && k <= 33 && k % 2 == 1) {
            rig.send(k - 7); // 7 pulls late, 5 chunks behind the cursor
        }
        rig.pull();
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.grows == 1 && stats.targetDepthChunks == 10 && stats.lateChunks == 5);
}

// Three large events and one small one: the (X + 1)-th largest, the small one, sizes the level.
void growIsSizedByTheSmallestOfTheTopEvents() {
    Rig rig{makeConfig({2, 3, 4, 10, 40}, 0)};
    for (std::uint32_t k = 0; k < 80; ++k) {
        const bool isHeld = (k == 20 || k == 22 || k == 24 || k == 30);
        if (!isHeld) {
            rig.send(k);
        }
        if (k == 29 || k == 31 || k == 33) {
            rig.send(k - 9); // 20, 22, 24: 9 pulls late, 7 chunks behind
        }
        if (k == 34) {
            rig.send(30); // 4 pulls late, 2 chunks behind
        }
        rig.pull();
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.grows == 1 && stats.lateChunks == 2 && stats.targetDepthChunks == 4);
}

// One spike delays 8 packets in a row: 8 late slots, but a single event.
void oneLateBurstDoesNotGrow() {
    Rig rig{makeConfig({2, 6}, 0)};
    for (std::uint32_t k = 0; k < 600; ++k) {
        if (k < 20 || k > 27) {
            rig.send(k);
        }
        if (k == 31) {
            for (std::uint32_t n = 20; n <= 27; ++n) {
                rig.send(n);
            }
        }
        rig.pull();
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.late == 8 && stats.grows == 0);
    CHECK(stats.longestLateRun == 8); // the grow window of 400 pulls has ended
}

// The delay jumps permanently above T: every slot is late, one unbroken run. It counts as several events.
void growsUnderLastingStarvation() {
    JitterConfig c = makeConfig({4, 10}, 0);
    c.resyncChunks = 200;
    Rig rig{c};
    for (std::uint32_t k = 0; k < 400; ++k) {
        if (k < 20) {
            rig.send(k);
        } else if (k >= 32) {
            rig.send(k - 12); // from packet 20 on, 12 pulls late
        }
        rig.pull();
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.grows == 1 && stats.targetDepthChunks == 10);
    CHECK(stats.concealed < 200); // grown before the resync restart
}

void shrinksAfterTheHoldWhenDepthStaysHigh() {
    // T = 10 and a calm link: the whole 10 chunks stay queued for the 800 pulls, so level 4 fits.
    Rig rig{makeConfig({4, 10}, 1)};
    playInOrder(rig, 0, 700);
    CHECK(rig.jb.getStats().shrinks == 0); // hold not over yet
    playInOrder(rig, 700, 3000);
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.shrinks == 1 && stats.grows == 0 && stats.targetDepthChunks == 4);
    CHECK(stats.concealed == 0 && stats.late == 0);
    CHECK(stats.skips > 0); // the regulator brought D down to the new T
    const std::uint32_t depth = JitterBufferTestAccess::getDepthSamples(rig.jb);
    CHECK(depth + 4 >= 4 * kFrames && depth <= 4 * kFrames + 4);
}

// In-order stream at T = 10 (lower level 4, which it could shrink to); the given packets never arrive.
JitterBuffer::Stats playWithLostPackets(const std::vector<std::uint32_t>& lost, std::uint32_t pulls) {
    Rig rig{makeConfig({4, 10}, 1)};
    for (std::uint32_t n = 0; n < pulls; ++n) {
        if (std::find(lost.begin(), lost.end(), n) == lost.end()) {
            rig.send(n);
        }
        rig.pull();
    }
    return rig.jb.getStats();
}

void shrinksWithAllowedLostPackets() {
    // Two lost packets (shrinkAllowedLost) in the first 800-pull window: they are not a dip, the shrink still happens.
    const JitterBuffer::Stats stats = playWithLostPackets({100, 300}, 850);
    CHECK(stats.shrinks == 1 && stats.concealed == 2 && stats.lostLastWindow == 2);
}

void doesNotShrinkWithTooManyLostPackets() {
    // Three lost packets in the first window block its shrink; the clean window after it shrinks.
    JitterBuffer::Stats stats = playWithLostPackets({100, 300, 500}, 850);
    CHECK(stats.shrinks == 0 && stats.lostLastWindow == 3);
    stats = playWithLostPackets({100, 300, 500}, 1700);
    CHECK(stats.shrinks == 1 && stats.lostLastWindow == 0);
}

// Wide queues for levels up to 40.
JitterConfig makeWideConfig(std::uint32_t startLevel) {
    JitterConfig c = makeConfig({2, 3, 4, 10, 40}, startLevel);
    c.inboxChunks = 64;
    c.storeChunks = 64;
    c.resyncChunks = 100;
    return c;
}

// In-order stream where packets 0..held-1 of every 50 arrive together `held` pulls late, so the contiguous D
// dips by `held` chunks. Not late while held < T.
JitterBuffer::Stats playWithHeldBlocks(const JitterConfig& config, std::uint32_t held, std::uint32_t pulls) {
    Rig rig{config};
    for (std::uint32_t k = 0; k < pulls; ++k) {
        if (held > 0 && k % 50 == held) {
            for (std::uint32_t n = k - held; n < k; ++n) {
                rig.send(n);
            }
        }
        if (held == 0 || k % 50 >= held) {
            rig.send(k);
        }
        rig.pull();
    }
    return rig.jb.getStats();
}

void shrinksStraightToTheLowestFittingLevel() {
    // A calm link at T = 40: the whole 40 chunks stay queued, so level 2 (T = 2) fits at once, in one shrink.
    const JitterBuffer::Stats stats = playWithHeldBlocks(makeWideConfig(4), 0, 1000);
    CHECK(stats.shrinks == 1 && stats.grows == 0 && stats.targetDepthChunks == 2);
    CHECK(stats.concealed == 0 && stats.late == 0);
}

void shrinkLevelFollowsTheJitterWithoutMarginBelowTen() {
    // From T = 10: a dip of m chunks needs a level P >= m (no margin below 10).
    CHECK(playWithHeldBlocks(makeWideConfig(3), 2, 3000).targetDepthChunks == 2);
    CHECK(playWithHeldBlocks(makeWideConfig(3), 3, 3000).targetDepthChunks == 3);
    CHECK(playWithHeldBlocks(makeWideConfig(3), 4, 3000).targetDepthChunks == 4);
    const JitterBuffer::Stats stats = playWithHeldBlocks(makeWideConfig(3), 4, 3000);
    CHECK(stats.shrinks == 1 && stats.grows == 0 && stats.late == 0);
    // 5 does not fit 4, and 10 is the next level.
    CHECK(playWithHeldBlocks(makeWideConfig(3), 5, 3000).shrinks == 0);
}

void shrinkKeepsTheMarginFromTen() {
    // From T = 40: a dip of 8 chunks fits level 10 (10 >= 8 + 1), a dip of 10 does not (10 < 10 + 1).
    CHECK(playWithHeldBlocks(makeWideConfig(4), 8, 3000).targetDepthChunks == 10);
    CHECK(playWithHeldBlocks(makeWideConfig(4), 9, 3000).targetDepthChunks == 10);
    CHECK(playWithHeldBlocks(makeWideConfig(4), 10, 3000).shrinks == 0);
}

// Packets 0..3 and one more packet are queued at T = 16; returns the span after one pull.
std::uint32_t getSpanWithLastPacket(std::uint32_t lastPacket) {
    JitterConfig c = makeConfig({16});
    c.inboxChunks = 64;
    c.storeChunks = 32;
    c.resyncChunks = 40;
    Rig rig{c};
    for (std::uint32_t n = 0; n < 4; ++n) {
        rig.send(n);
    }
    rig.send(lastPacket);
    rig.pull();
    return JitterBufferTestAccess::getSpanChunks(rig.jb);
}

void gapsOfUpToEightSlotsAreBridged() {
    // Cursor 3 slots before packet 0 (anchored 16 behind packet 12): packets 0..3 are 3..6 ahead, then 8 missing
    // slots (7..14), then packet 12 at 15: it is part of the span.
    CHECK(getSpanWithLastPacket(12) == 16);
    // Anchored one slot later, packets 0..3 are 2..5 ahead and packet 13 follows 9 missing slots (6..14): a stray.
    CHECK(getSpanWithLastPacket(13) == 6);
}

void strayPacketFarAheadStaysQueued() {
    // Packet 40 arrives at pull 10, 30 slots ahead of the cursor: not counted in the span, but kept and played on time.
    JitterConfig c = makeConfig({4});
    c.resyncChunks = 100;
    Rig rig{c};
    for (std::uint32_t k = 0; k < 40; ++k) {
        rig.send(k);
        if (k == 10) {
            rig.send(40);
        }
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(k - 4))));
        if (k == 20) {
            CHECK(JitterBufferTestAccess::getSpanChunks(rig.jb) == 4);
        }
    }
    for (std::uint32_t k = 40; k < 50; ++k) {
        rig.send(k + 1);
        CHECK(rig.pull() == getChunkOf(getValue(k - 4)));
    }
    CHECK(rig.jb.getStats().late == 0 && rig.jb.getStats().concealed == 0);
}

void reorderDipsBlockAShrink() {
    // Dips of 7 chunks at T = 10 need level 10 itself (4 < 7, and 10 >= 7 + 1).
    const JitterBuffer::Stats stats = playWithHeldBlocks(makeConfig({4, 10}, 1), 7, 3000);
    CHECK(stats.shrinks == 0 && stats.grows == 0 && stats.late == 0 && stats.concealed == 0);
}

// Feeds 60 s of packets whose arrival pull is given per packet, and checks that the level settles:
// at most one grow, and no change, late or concealed slot in the second half.
void checkNoPumping(const JitterConfig& config, const std::vector<std::uint32_t>& arrivalPull) {
    Rig rig{config};
    const auto kPulls = static_cast<std::uint32_t>(arrivalPull.size());
    std::vector<std::vector<std::uint32_t>> arrivals(kPulls + 64);
    for (std::uint32_t n = 0; n < kPulls; ++n) {
        arrivals[arrivalPull[n]].push_back(n);
    }
    JitterBuffer::Stats at30s;
    for (std::uint32_t k = 0; k < kPulls; ++k) {
        for (const std::uint32_t n : arrivals[k]) {
            rig.send(n);
        }
        rig.pull();
        if (k == kPulls / 2) {
            at30s = rig.jb.getStats();
        }
    }
    const JitterBuffer::Stats end = rig.jb.getStats();
    CHECK(end.grows <= 1); // it may climb once at the start, then it only settles lower
    CHECK(end.grows == at30s.grows && end.shrinks == at30s.shrinks);
    CHECK(end.late == at30s.late && end.concealed == at30s.concealed);
}

constexpr std::uint32_t kMinute = 240'000; // pulls of 0.25 ms

JitterConfig makeLongConfig(std::uint32_t startLevel) {
    JitterConfig c;
    c.depthLevelsChunks = {2, 3, 4, 10, 40};
    c.startLevel = startLevel;
    c.adjustDeadbandSamples = 2; // default 20 does not fit a 4-sample chunk
    return c;
}

// A queue in front of the link: a packet never overtakes the one before it, and the delay falls by one per packet.
// The delay swings between 5 and 12 pulls.
void noPumpingWithQueueingDelay() {
    std::vector<std::uint32_t> arrivalPull;
    std::uint32_t delay = 8; // the first packet already carries a typical delay
    for (std::uint32_t n = 0; n < kMinute; ++n) {
        delay = std::max((n * 7) % 13, delay > 0 ? delay - 1 : 0);
        arrivalPull.push_back(n + delay);
    }
    checkNoPumping(makeLongConfig(2), arrivalPull);
}

// Every packet has its own delay of 0..8 pulls, so packets overtake each other and holes open at the cursor.
void noPumpingWithReordering() {
    std::vector<std::uint32_t> arrivalPull;
    for (std::uint32_t n = 0; n < kMinute; ++n) {
        arrivalPull.push_back(n + (n * 7) % 9);
    }
    checkNoPumping(makeLongConfig(3), arrivalPull); // T = 10 covers it
}

// A sender clock off by 500 ppm: the regulator skips or repeats, nothing is concealed.
void absorbsClockDrift(double ratio) {
    Rig rig{makeConfig()};
    constexpr std::uint32_t kPulls = 100'000; // 25 s
    std::uint32_t next = 0;
    for (std::uint32_t k = 0; k < kPulls; ++k) {
        while (static_cast<double>(next) * ratio <= k) {
            rig.send(next++);
        }
        rig.pull();
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.concealed == 0 && stats.late == 0 && stats.dropped == 0);
    CHECK(stats.grows == 0 && stats.shrinks == 0);
    CHECK(ratio < 1 ? stats.skips > 0 : stats.repeats > 0);
    const std::uint32_t depth = JitterBufferTestAccess::getDepthSamples(rig.jb);
    CHECK(depth >= 4 * kFrames - 6 && depth <= 4 * kFrames + 6);
}

void driftIsAbsorbed() {
    absorbsClockDrift(1.0 - 500e-6); // sender fast: queue grows, samples are skipped
    absorbsClockDrift(1.0 + 500e-6); // sender slow: queue drains, samples are repeated
}

void timestampsWrapAround() {
    // The stream crosses 2^32 after 8 packets; packets 9 and 10 swap places.
    Rig rig{makeConfig(), 0xFFFF'FFFFu - 8 * kFrames};
    const std::uint32_t order[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 9, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    std::uint32_t k = 0;
    for (const std::uint32_t n : order) {
        rig.send(n);
        const Samples out = rig.pull();
        CHECK(out == (k < 4 ? kSilence : getChunkOf(getValue(k - 4))));
        ++k;
    }
    const JitterBuffer::Stats stats = rig.jb.getStats();
    CHECK(stats.late == 0 && stats.concealed == 0 && stats.dropped == 0);
}

} // namespace

int main() {
    inOrder();
    reordered();
    lossPlaysSilence();
    lateIsDiscardedAndCounted();
    duplicatesAreIgnored();
    farPacketRestartsTheStream();
    idleSenderRestarts();
    markedPacketAfterGapIsNotALoss();
    markedPacketAfterIdleKeepsTheLevel();
    unmarkedGapBehavesAsBefore();
    duplicateMarkedPacketKeepsTheLoss();
    reorderedMarkedPacketKeepsTheSuccessor();
    staleMarkedPacketAfterIdleDoesNothing();
    startupBacklogIsAnchored();
    depthStopsAtTheFirstHole();
    inboxFullDropsPackets();
    storeFullDropsNewPackets();
    consumeOneMoreAndOneFewerSamples();
    concurrentAddAndPull();
    growsAfterTooManyLateEvents();
    doesNotGrowWithFewLateEvents();
    growsSeveralLevelsAtOnce();
    growIsSizedByTheSmallestOfTheTopEvents();
    oneLateBurstDoesNotGrow();
    growsUnderLastingStarvation();
    shrinksWithAllowedLostPackets();
    doesNotShrinkWithTooManyLostPackets();
    shrinksAfterTheHoldWhenDepthStaysHigh();
    shrinksStraightToTheLowestFittingLevel();
    shrinkLevelFollowsTheJitterWithoutMarginBelowTen();
    shrinkKeepsTheMarginFromTen();
    reorderDipsBlockAShrink();
    gapsOfUpToEightSlotsAreBridged();
    strayPacketFarAheadStaysQueued();
    noPumpingWithQueueingDelay();
    noPumpingWithReordering();
    driftIsAbsorbed();
    timestampsWrapAround();
    std::cout << "jitter buffer: all passed\n";
    return 0;
}
