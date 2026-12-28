#pragma once

#include "audio/AudioConfig.hpp"
#include "Input.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <vector>

// One RTP packet of mono audio, widened to int32.
struct Chunk {
    std::uint32_t timestamp = 0;
    bool isTalkspurtStart = false;
    std::array<std::int32_t, kMaxFrames> samples{};
};

// Signed distance between two RTP timestamps. Always compare through it, because timestamps wrap around.
constexpr std::int32_t computeDistance(std::uint32_t from, std::uint32_t to) {
    return static_cast<std::int32_t>(to - from);
}

constexpr bool isBefore(std::uint32_t a, std::uint32_t b) {
    return computeDistance(b, a) < 0;
}

// How many pulls of a chunk to get a given number of ms of audio, rounded up.
constexpr std::uint64_t getPullCountForMs(std::uint32_t ms, const AudioConfig& audio) {
    if (audio.framesPerChunk == 0) {
        return 0;
    }
    const std::uint64_t msSamplesPerPull = std::uint64_t{1000} * audio.framesPerChunk;
    return (std::uint64_t{ms} * audio.sampleRate + msSamplesPerPull - 1) / msSamplesPerPull;
}

// How many finished slots behind the cursor we remember as played.
constexpr std::uint8_t kHistory{64};
static_assert(kHistory > 0 && kHistory <= 64); // playedHistory_ is one 64-bit word

// Upper limits for the settings, checked by validate() in Config.hpp.
constexpr std::uint32_t kMaxDepthLevels = 16;
constexpr std::uint32_t kMaxInboxChunks = 4096;
constexpr std::uint32_t kMaxStoreChunks = 4096;
constexpr std::uint32_t kMaxGrowLateEvents = 64;
constexpr std::uint32_t kMaxGrowLateRunChunks = 65'535;
constexpr std::uint32_t kMaxShrinkAllowedLost = 65'535;
constexpr std::uint32_t kMaxGrowWindowMs = 60'000;   // one minute
constexpr std::uint32_t kMaxShrinkHoldMs = 600'000;  // 10 minutes
constexpr std::uint32_t kMaxAdjustEveryPulls = 65'535;
constexpr std::uint32_t kMaxSmoothingPulls = 65'535;
static_assert(kMaxInboxChunks + 1 <= std::numeric_limits<std::uint16_t>::max());
static_assert(kMaxStoreChunks <= std::numeric_limits<std::uint16_t>::max());

// All settings of one JitterBuffer. Defaults are for 2.67 ms chunks (12 kHz, 32 samples).
// What each field does: README, JitterConfig. The limits are checked by validate() in Config.hpp.
struct JitterConfig {
    // Allowed target depths T, in chunks; T only moves to a neighbour in this list.
    std::vector<std::uint32_t> depthLevelsChunks{2, 4, 10, 40};
    // Index of the level used at start and after every restart.
    std::uint32_t startLevel = 1;
    std::uint32_t inboxChunks = 256;  // between add() and pull()
    std::uint32_t storeChunks = 256;  // packets waiting for their slot
    // A packet further than this from the stream is a new stream; this many missing slots in a row mean the sender stopped.
    std::uint32_t resyncChunks = 200;
    // More late events than this within one window raise the level; a run of consecutive late slots is one event.
    std::uint32_t growLateEvents = 3;
    // A run of consecutive late slots counts as one more event per this many slots, so lasting starvation grows too.
    std::uint32_t growLateRunChunks = 20;
    std::uint32_t growWindowMs = 1000;
    // The level drops after the depth stayed above the lower level's need for this long.
    std::uint32_t shrinkHoldMs = 5000;
    // Spare chunks that must remain above the worst dip of D seen in the window after a shrink.
    std::uint32_t shrinkMarginChunks = 1;
    // A shrink is refused when more slots than this were lost within the window. A value to tune from measurements.
    std::uint32_t shrinkAllowedLost = 2;
    // Time constant of the depth average the drift regulator reads.
    std::uint32_t depthSmoothingPulls = 400;
    // The regulator does nothing while the average is this close to T.
    std::uint32_t adjustDeadbandSamples = 16;
    // The regulator repeats or skips at most one sample per this many pulls.
    std::uint32_t adjustEveryPulls = 2;
    // Levels from this T on keep the shrink margin; the small ones need none.
    std::uint32_t marginFromChunks = 10;
    // The queue is followed across holes of at most this many missing slots; a packet beyond a longer gap is a stray.
    std::uint32_t maxHoleChunks = 8;

    bool operator==(const JitterConfig& other) const = default;
};

// Turns packets that arrive whenever into exactly one chunk per pull, on time.
// One stream (one SSRC) per buffer. How it works: README, Jitter buffer.
//
// Threading: add() runs on the RTP receive thread and only copies into a lock-free inbox.
// pull() runs on the consumer thread, does all the rest and never waits.
class JitterBuffer final : public Input {
  public:
    // Numbers for display, see README, Stats line.
    struct Stats {
        std::uint64_t received = 0;
        std::uint64_t late = 0;       // packets that came after their slot started
        std::uint64_t concealed = 0;  // slots that were not fully filled by their packet; they play silence
        std::uint64_t dropped = 0;    // inbox or store was full
        std::uint64_t grows = 0;      // times the level went up
        std::uint64_t shrinks = 0;    // times the level went down
        std::uint64_t depth = 0;      // chunks queued after the last pull
        std::uint64_t smoothedDepthSamples = 0;
        std::uint64_t targetDepthChunks = 0;    // T
        std::uint64_t repeats = 0;    // times one sample was played twice
        std::uint64_t skips = 0;      // times one sample was skipped
        std::uint64_t insertedSilenceSlots = 0; // pulls of silence inserted after a grow
        std::uint64_t minDepthLastWindow = 0;   // TEMP: smallest D of the last finished shrink window, samples
        std::uint64_t lostLastWindow = 0;       // TEMP: lost slots in the last finished shrink window
        std::uint64_t lateChunks = 0;           // TEMP: the lateness in chunks that sized the last grow
        std::uint64_t longestLateRun = 0;       // TEMP: longest run of consecutive late slots in the last finished grow window
    };

    // audio.framesPerChunk must match the sender's.
    JitterBuffer(const AudioConfig& audio, const JitterConfig& config = {});

    // RTP receive thread. Never blocks; drops the packet when the inbox is full.
    // isTalkspurtStart is the RTP marker: the sender was silent before this packet.
    void add(std::uint32_t timestamp, const std::int16_t* packetSamples, std::uint16_t packetFrames,
             bool isTalkspurtStart = false);

    // Any thread.
    [[nodiscard]] Stats getStats() const;

  protected:
    // Consumer thread, called by Input::pull().
    const std::int32_t* produce() override;

  private:
    friend struct JitterBufferTestAccess; // lets tests look inside

    // Target depth T of the current level, in chunks.
    std::uint32_t getTargetChunks() const;
    // The depth D in samples: the run of queued chunks that starts at the cursor's slot and has no hole,
    // minus what the cursor already played of its own.
    std::uint32_t getDepthSamples();
    // Timestamp of the chunk the cursor is in.
    std::uint32_t getSlotTimestamp() const;
    // The queued chunk right after the cursor's chunk, or nullptr.
    const Chunk* getNextChunk(bool isDue) const;
    // Sets how many samples the next pull consumes: frames - 1, frames or frames + 1.
    void setConsume(std::uint16_t newConsumeSamples);
    void advance(std::uint16_t advanceSamples);

    // The store is a min-heap on the timestamp. Nothing allocates, the memory is reserved.
    // Returns false when the chunk was a duplicate or the store was full (then it counts as dropped).
    bool pushChunk(const Chunk& chunk);
    void popChunk();

    // Moves packets from the inbox to the store.
    void drain();
    // Places the cursor for a new stream.
    void anchor();
    void accept(const Chunk& chunk);
    // A marked packet ends a pause: the silent slots before it are not lost, and the level stays.
    void startTalkspurt(const Chunk& chunk);
    // True if the packet is ahead of the cursor and newer than everything queued.
    bool isFreshStart(const Chunk& chunk) const;
    void restart();
    // The cursor finished a slot. Returns false when the stream stopped (restart() has run).
    bool finish(bool isReal);

    // Once per pull while playing: grow, shrink and the drift regulator. Rules: README, Policy.
    void updatePolicy();
    void growLevel(std::uint32_t depthSamples);
    void restartShrinkWindow();
    // The contiguous D is cut by a hole at this slot: remember the dip until the slot has played.
    void noteHoleDip(std::uint64_t holeSlot, std::uint32_t depthSamples);
    // A packet arrived after its slot started, lateChunks chunks behind the cursor; a run of consecutive late slots
    // is one event.
    void recordLate(std::uint32_t slotTimestamp, std::uint32_t lateChunks);
    // Keeps the growLateEvents + 1 largest event lateness values of the window, largest first.
    void insertLateLevel(std::uint32_t lateChunks);
    // The smallest level whose T covers the jitter plus its margin, or the top level.
    std::uint32_t getLevelFor(std::uint32_t jitterChunks) const;
    void restartGrowWindow();
    // Copies the current numbers for getStats().
    void publish();

    // JitterConfig converted to the types the internals use.
    std::uint16_t inboxChunks_;
    std::uint16_t storeChunks_;
    std::uint32_t resyncChunks_;
    std::uint32_t growLateEvents_;
    std::uint32_t growLateRunChunks_;
    std::uint32_t growWindowPulls_;
    std::uint32_t shrinkHoldPulls_;
    std::uint32_t shrinkMarginChunks_;
    std::uint32_t shrinkAllowedLost_;
    std::uint32_t smoothingPulls_;
    std::uint32_t deadbandSamples_;
    std::uint32_t adjustEveryPulls_;
    std::uint32_t marginFromChunks_;
    std::uint32_t maxHoleChunks_;
    std::uint32_t levelCount_;
    std::uint32_t startLevel_;
    std::array<std::uint16_t, kMaxDepthLevels> levels_{}; // depthLevelsChunks, copied

    // Single producer, single consumer: add() writes, pull() reads.
    std::vector<Chunk> inbox_; // inboxChunks + 1 slots, so full and empty differ
    std::atomic<std::uint16_t> inboxReadIndex_{0};
    std::atomic<std::uint16_t> inboxWriteIndex_{0};
    static_assert(std::atomic<std::uint16_t>::is_always_lock_free);

    // Consumer thread only.
    std::vector<Chunk> store_;
    std::vector<std::uint8_t> presentSlots_; // scratch of getDepthSamples(): which slots from the cursor on are queued
    std::array<std::int32_t, kMaxFrames> silenceChunk_{};
    std::array<std::int32_t, kMaxFrames> outChunk_{};
    std::array<std::int32_t, kMaxFrames + 1> timeline_{}; // samples consumed this pull
    std::uint32_t cursorTimestamp_ = 0; // timestamp of the next sample to play
    std::uint16_t cursorOffset_ = 0;    // position of the cursor inside its chunk
    // Samples the next pull consumes (frames - 1, frames or frames + 1), while it always plays frames.
    // The regulator sets it every pull, unless a test pinned it.
    std::uint16_t consumeSamples_;
    bool consumePinned_ = false;
    std::uint32_t insertPulls_ = 0; // pulls of silence still to insert
    bool streamStarted_ = false;
    bool streamAnchoring_ = false;   // started this drain, cursor not placed yet
    bool streamPlaying_ = false;     // a real slot has played
    std::uint32_t missingSlots_ = 0; // slots in a row without real audio
    // Set when the stream went idle: what a marked packet that follows takes back.
    bool isIdleResumable_ = false;
    std::uint32_t idleLevel_ = 0;
    std::uint32_t idleMissingSlots_ = 0;
    std::uint32_t newestTimestamp_ = 0; // newest timestamp seen while anchoring
    // True when everything of the cursor's slot before cursorOffset_ came from its own packet.
    bool slotIntact_ = true;
    // Bit i: the slot i + 1 chunks before the cursor's was real audio.
    std::uint64_t playedHistory_ = 0;

    // Policy state.
    std::uint32_t level_ = 0;          // index into levels_
    std::uint32_t lateEventsInWindow_ = 0;  // late events in the current grow window
    std::uint32_t lateRunLength_ = 0;       // consecutive late slots up to the last late one; 0 = none
    std::uint32_t lastLateTimestamp_ = 0;
    std::uint32_t longestLateRunInWindow_ = 0;
    std::uint32_t lateRunChunks_ = 0;       // the largest lateness in the current late run
    std::array<std::uint16_t, kMaxGrowLateEvents + 1> lateLevels_{};
    std::uint32_t lateLevelCount_ = 0;
    std::uint32_t pullsInGrowWindow_ = 0;
    std::uint32_t pullsInShrinkWindow_ = 0;
    std::uint32_t minDepthSamples_ = std::numeric_limits<std::uint32_t>::max(); // smallest D in the shrink window
    double smoothedDepthSamples_ = 0;  // est
    bool isSmoothedSeeded_ = false;
    std::uint32_t pullsSinceAdjust_ = 0;
    std::uint32_t depthRunChunks_ = 0;   // the run behind the last getDepthSamples()
    std::uint32_t depthSpanChunks_ = 0;  // chunks from the cursor's slot to the newest queued one, holes included
    std::uint32_t lostInWindow_ = 0;     // lost slots in the current shrink window
    std::uint64_t finishedSlots_ = 0;    // slots the cursor has finished since the stream started
    // Lowest contiguous D while a hole sat at `slot`. Applied to minD only if that slot plays real audio:
    // a hole whose packet is lost is not a dip of the buffer.
    struct HoleDip {
        std::uint64_t slot = std::numeric_limits<std::uint64_t>::max(); // max = unused
        std::uint32_t minDepthSamples = 0;
    };
    std::vector<HoleDip> holeDips_; // ring keyed by finishedSlots_

    // Counters for display. droppedCount_ is changed from both threads.
    std::atomic<std::uint64_t> receivedCount_{0};
    std::atomic<std::uint64_t> lateCount_{0};
    std::atomic<std::uint64_t> concealedCount_{0};
    std::atomic<std::uint64_t> droppedCount_{0};
    std::atomic<std::uint64_t> growCount_{0};
    std::atomic<std::uint64_t> shrinkCount_{0};
    std::atomic<std::uint64_t> repeatCount_{0};
    std::atomic<std::uint64_t> skipCount_{0};
    std::atomic<std::uint64_t> insertedCount_{0};
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint16_t> depthChunks_{0};
    std::atomic<std::uint16_t> targetChunks_{0};
    std::atomic<std::uint32_t> smoothedDepthStat_{0};
    std::atomic<std::uint32_t> minDepthLastWindowStat_{0}; // TEMP
    std::atomic<std::uint32_t> lostLastWindowStat_{0};     // TEMP
    std::atomic<std::uint32_t> lateChunksStat_{0};         // TEMP
    std::atomic<std::uint32_t> longestLateRunStat_{0};     // TEMP
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
};

// Prints one line of Stats, without a newline. README, Stats line.
std::ostream& operator<<(std::ostream& outStream, const JitterBuffer::Stats& jitterStats);
