#include "Config.hpp"

#include "audio/AudioConfig.hpp"
#include "jitter/JitterBuffer.hpp"

#include <asio/ip/address_v4.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace {

// First error of a list of (failed, message) checks.
struct Check {
    bool failed;
    const char* message;
};

template <std::size_t N> // std array-bound type
std::optional<std::string> first(const Check (&checks)[N]) {
    for (const Check& check : checks) {
        if (check.failed) {
            return check.message;
        }
    }
    return std::nullopt;
}

bool isIpv4Address(const std::string& address) {
    std::error_code error;
    asio::ip::make_address_v4(address, error);
    return !error;
}

std::optional<std::string> common(const std::string& bindAddress,
                                  std::chrono::seconds statsInterval, int rtPriorityOffset) {
    return first({
        {bindAddress.empty(), "bindAddress must not be empty"},
        {!isIpv4Address(bindAddress), "bindAddress must be an IPv4 address"},
        {statsInterval.count() <= 0, "statsInterval must be > 0"},
        {rtPriorityOffset < 0, "rtPriorityOffset must be >= 0"},
        // SCHED_FIFO priorities are 1..99 and the base is 1.
        {rtPriorityOffset > 98, "rtPriorityOffset must be <= 98"},
    });
}

} // namespace

std::optional<std::string> validate(const AudioConfig& c) {
    return first({
        {c.sampleRate == 0, "sampleRate must be > 0"},
        {c.sampleRate > kMaxSampleRate, "sampleRate must be <= 192000"},
        {c.framesPerChunk == 0, "framesPerChunk must be > 0"},
        {c.framesPerChunk > kMaxFrames, "framesPerChunk must be <= kMaxFrames (960)"},
    });
}

std::optional<std::string> validate(const DeviceConfig& c) {
    return first({
        {c.sampleRate == 0, "device sampleRate must be > 0"},
        {c.sampleRate > kMaxSampleRate, "device sampleRate must be <= 192000"},
        {c.framesPerChunk == 0, "device framesPerChunk must be > 0"},
        {c.framesPerChunk > kMaxFramesPerSlice, "device framesPerChunk must be <= 16384"},
        {c.framesPerChunk > c.maxFramesPerSlice, "device framesPerChunk must be <= maxFramesPerSlice"},
        {c.playoutChunks == 0, "playoutChunks must be > 0"},
        {c.minreqChunks == 0, "minreqChunks must be > 0"},
        {c.captureChunks == 0, "captureChunks must be > 0"},
        {c.maxFramesPerSlice == 0, "maxFramesPerSlice must be > 0"},
        {c.minreqChunks > c.playoutChunks, "minreqChunks must be <= playoutChunks"},
        {c.playoutChunks > kMaxDeviceChunks, "playoutChunks must be <= 64"},
        {c.minreqChunks > kMaxDeviceChunks, "minreqChunks must be <= 64"},
        {c.captureChunks > kMaxDeviceChunks, "captureChunks must be <= 64"},
        {c.maxFramesPerSlice > kMaxFramesPerSlice, "maxFramesPerSlice must be <= 16384"},
    });
}

// Comparisons are written so that NaN fails them: a NaN fraction is rejected.
std::optional<std::string> validate(const JitterConfig& c) {
    const std::vector<std::uint32_t>& levels = c.depthLevelsChunks;
    const bool hasLevels = !levels.empty() && levels.size() <= kMaxDepthLevels;
    const bool isIncreasing = std::is_sorted(levels.begin(), levels.end()) &&
                              std::adjacent_find(levels.begin(), levels.end()) == levels.end();
    // Only meaningful once the list is non-empty (checked first).
    const std::uint32_t topLevel = levels.empty() ? 0 : levels.back();
    return first({
        {levels.empty(), "jitter depthLevelsChunks must not be empty"},
        {levels.size() > kMaxDepthLevels, "jitter depthLevelsChunks must have <= 16 levels"},
        {!isIncreasing, "jitter depthLevelsChunks must be strictly increasing"},
        {hasLevels && levels.front() == 0, "jitter depthLevelsChunks must be >= 1"},
        {c.inboxChunks == 0, "jitter inboxChunks must be > 0"},
        {c.inboxChunks > kMaxInboxChunks, "jitter inboxChunks must be <= 4096"},
        {c.storeChunks == 0, "jitter storeChunks must be > 0"},
        {c.storeChunks > kMaxStoreChunks, "jitter storeChunks must be <= 4096"},
        {topLevel > c.storeChunks, "jitter depthLevelsChunks must be <= storeChunks"},
        {c.startLevel >= levels.size(), "jitter startLevel must be < number of depthLevelsChunks"},
        {c.resyncChunks == 0, "jitter resyncChunks must be > 0"},
        {c.resyncChunks <= topLevel, "jitter resyncChunks must be > the top depth level"},
        {c.growLateEvents == 0, "jitter growLateEvents must be > 0"},
        {c.growLateEvents > kMaxGrowLateEvents, "jitter growLateEvents must be <= 64"},
        {c.growLateRunChunks == 0, "jitter growLateRunChunks must be > 0"},
        {c.growLateRunChunks > kMaxGrowLateRunChunks, "jitter growLateRunChunks must be <= 65535"},
        {c.growWindowMs == 0, "jitter growWindowMs must be > 0"},
        {c.growWindowMs > kMaxGrowWindowMs, "jitter growWindowMs must be <= 60000"},
        {c.shrinkHoldMs == 0, "jitter shrinkHoldMs must be > 0"},
        {c.shrinkHoldMs > kMaxShrinkHoldMs, "jitter shrinkHoldMs must be <= 600000"},
        {c.shrinkMarginChunks > topLevel, "jitter shrinkMarginChunks must be <= the top depth level"},
        {c.shrinkAllowedLost > kMaxShrinkAllowedLost, "jitter shrinkAllowedLost must be <= 65535"},
        {c.depthSmoothingPulls == 0, "jitter depthSmoothingPulls must be > 0"},
        {c.depthSmoothingPulls > kMaxSmoothingPulls, "jitter depthSmoothingPulls must be <= 65535"},
        {c.adjustEveryPulls == 0, "jitter adjustEveryPulls must be > 0"},
        {c.adjustEveryPulls > kMaxAdjustEveryPulls, "jitter adjustEveryPulls must be <= 65535"},
        {c.marginFromChunks == 0, "jitter marginFromChunks must be >= 1"},
        {c.maxHoleChunks > c.storeChunks, "jitter maxHoleChunks must be <= storeChunks"},
    });
}

// A one-chunk change of the target must always be acted on: the band is under
// a chunk. Needs validate(audio): framesPerChunk is bounded there.
std::optional<std::string> bandsFit(const JitterConfig& jitter, const AudioConfig& audio) {
    if (jitter.adjustDeadbandSamples >= audio.framesPerChunk) {
        return "jitter adjustDeadbandSamples must be < framesPerChunk";
    }
    return std::nullopt;
}

// accept() widens resyncChunks * framesPerChunk to int64, but computeDistance()
// returns int32, so a resync window beyond INT32_MAX could never be reached
// and the stream would never restart: the product must fit int32.
std::optional<std::string> resyncFits(const JitterConfig& jitter, const AudioConfig& audio) {
    constexpr std::uint64_t kLimit = std::numeric_limits<std::int32_t>::max();
    if (static_cast<std::uint64_t>(jitter.resyncChunks) * audio.framesPerChunk > kLimit) {
        return "jitter resyncChunks * framesPerChunk must fit in int32";
    }
    return std::nullopt;
}

std::optional<std::string> validate(const ClientConfig& c) {
    if (auto error = validate(c.audio)) return error;
    if (auto error = validate(c.device)) return error;
    if (auto error = validate(c.jitter)) return error;
    if (auto error = resyncFits(c.jitter, c.audio)) return error;
    if (auto error = bandsFit(c.jitter, c.audio)) return error;
    // The CoreAudio mic drops callbacks larger than its maxFramesPerSlice
    // scratch. Those are in device frames, which are unknown here; a chunk is
    // the least that can work.
    if (c.device.maxFramesPerSlice < c.audio.framesPerChunk) {
        return "maxFramesPerSlice must be >= framesPerChunk";
    }
    if (std::uint64_t{c.device.framesPerChunk} * c.audio.sampleRate !=
        std::uint64_t{c.audio.framesPerChunk} * c.device.sampleRate) {
        return "device period must last exactly one chunk (device.framesPerChunk / "
               "device.sampleRate == framesPerChunk / sampleRate)";
    }
    return common(c.bindAddress, c.statsInterval, c.rtPriorityOffset);
}

std::optional<std::string> validate(const ServerConfig& c) {
    if (auto error = validate(c.audio)) return error;
    if (auto error = validate(c.jitter)) return error;
    if (auto error = resyncFits(c.jitter, c.audio)) return error;
    if (auto error = bandsFit(c.jitter, c.audio)) return error;
    return common(c.bindAddress, c.statsInterval, c.rtPriorityOffset);
}
