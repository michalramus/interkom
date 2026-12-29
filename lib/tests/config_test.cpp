// Config validation: defaults pass, each bad value reports an error.

#include "audio/AudioConfig.hpp"
#include "check.hpp"
#include "Clock.hpp"
#include "Config.hpp"
#include "jitter/JitterBuffer.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

void defaultsAreValid() {
    CHECK(!validate(AudioConfig{}));
    CHECK(!validate(DeviceConfig{}));
    CHECK(!validate(JitterConfig{}));
    CHECK(!validate(ClientConfig{}));
    CHECK(!validate(ServerConfig{}));
}

void defaultsKeepToday() {
    const AudioConfig audio;
    CHECK(audio.sampleRate == 12000);
    CHECK(audio.framesPerChunk == 32);
    const DeviceConfig device;
    CHECK(device.playoutChunks == 2 && device.minreqChunks == 1 && device.captureChunks == 1);
    CHECK(device.sampleRate == 48000 && device.framesPerChunk == 128);
    CHECK(device.maxFramesPerSlice == 4096);
    const JitterConfig jitter;
    CHECK((jitter.depthLevelsChunks == std::vector<std::uint32_t>{2, 4, 10, 40}));
    CHECK(jitter.startLevel == 1);
    CHECK(jitter.inboxChunks == 256 && jitter.storeChunks == 256 && jitter.resyncChunks == 200);
    CHECK(jitter.growLateEvents == 3 && jitter.growLateRunChunks == 20 && jitter.growWindowMs == 1000);
    CHECK(jitter.shrinkHoldMs == 5000 && jitter.shrinkMarginChunks == 1);
    CHECK(jitter.shrinkAllowedLost == 2);
    CHECK(jitter.depthSmoothingPulls == 400);
    CHECK(jitter.adjustDeadbandSamples == 16 && jitter.adjustEveryPulls == 2);
    CHECK(jitter.marginFromChunks == 10 && jitter.maxHoleChunks == 8);
    const ClientConfig client;
    CHECK(client.bindAddress == "0.0.0.0");
    CHECK(client.statsInterval == std::chrono::seconds{1});
    CHECK(client.rtPriorityOffset == 10);
    const ServerConfig server;
    CHECK(server.bindAddress == "0.0.0.0");
    CHECK(server.statsInterval == std::chrono::seconds{1});
    CHECK(server.rtPriorityOffset == 10);
    CHECK(server.audio.sampleRate == 12000 && server.audio.framesPerChunk == 32);
}

void tick() {
    using std::chrono::nanoseconds;
    const auto start = std::chrono::steady_clock::time_point{};
    const AudioConfig audio; // 12 kHz, 32 frames: 2666.67 us, 3 ticks are exactly 8 ms
    CHECK(tickDeadline(start, 3, audio) - start == nanoseconds{8'000'000});
    // 48 kHz / 32 frames = 666.67 us: 1500 ticks are exactly one second.
    AudioConfig odd;
    odd.sampleRate = 48000;
    CHECK(tickDeadline(start, 1500, odd) - start == std::chrono::seconds{1});
    CHECK(tickDeadline(start, 0, odd) == start);
    // Rate above 1e6 * frames: the period is under 1 us, yet ticks still advance.
    AudioConfig fast;
    fast.sampleRate = 100'000'000;
    CHECK(tickDeadline(start, 1'000'000, fast) - start == std::chrono::milliseconds{320});
    // A year of ticks does not overflow.
    const std::uint64_t year = 375ull * 3600 * 24 * 365;
    CHECK(tickDeadline(start, year, audio) - start == std::chrono::seconds{3600ll * 24 * 365});
}

void audio() {
    AudioConfig c;
    c.sampleRate = 0;
    CHECK(validate(c));
    c = {};
    c.framesPerChunk = 0;
    CHECK(validate(c));
    c.framesPerChunk = kMaxFrames;
    CHECK(!validate(c));
    c.framesPerChunk = kMaxFrames + 1;
    CHECK(validate(c));
    c.framesPerChunk = 100'000'000; // wide field: representable, so a range check rejects it
    CHECK(validate(c));
    c = {};
    c.sampleRate = kMaxSampleRate; // 192 kHz
    CHECK(!validate(c));
    c.sampleRate = kMaxSampleRate + 1;
    CHECK(validate(c));
    c.sampleRate = 0xFFFF'FFFFu;
    CHECK(validate(c));
}

void device() {
    DeviceConfig c;
    c.sampleRate = 0;
    CHECK(validate(c));
    c.sampleRate = kMaxSampleRate;
    CHECK(!validate(c));
    c.sampleRate = kMaxSampleRate + 1;
    CHECK(validate(c));
    c = {};
    c.framesPerChunk = 0;
    CHECK(validate(c));
    c.framesPerChunk = c.maxFramesPerSlice;
    CHECK(!validate(c));
    c.framesPerChunk = c.maxFramesPerSlice + 1;
    CHECK(validate(c));
    c = {};
    c.maxFramesPerSlice = kMaxFramesPerSlice;
    c.framesPerChunk = kMaxFramesPerSlice;
    CHECK(!validate(c));
    c.framesPerChunk = kMaxFramesPerSlice + 1;
    CHECK(validate(c));
    c = {};
    c.playoutChunks = 0;
    CHECK(validate(c));
    c = {};
    c.minreqChunks = 0;
    CHECK(validate(c));
    c = {};
    c.captureChunks = 0;
    CHECK(validate(c));
    c = {};
    c.maxFramesPerSlice = 0;
    CHECK(validate(c));
    c = {};
    c.minreqChunks = c.playoutChunks;
    CHECK(!validate(c));
    c.minreqChunks = c.playoutChunks + 1;
    CHECK(validate(c));

    // Each count is capped at kMaxDeviceChunks (64): the Pulse byte products
    // are then at most 64 * 960 * 2, far below uint32.
    static_assert(kMaxDeviceChunks == 64);
    c = {};
    c.playoutChunks = kMaxDeviceChunks;
    CHECK(!validate(c));
    c.playoutChunks = kMaxDeviceChunks + 1;
    CHECK(validate(c));
    c = {};
    c.playoutChunks = kMaxDeviceChunks;
    c.minreqChunks = kMaxDeviceChunks;
    CHECK(!validate(c));
    c = {};
    c.captureChunks = kMaxDeviceChunks;
    CHECK(!validate(c));
    c.captureChunks = kMaxDeviceChunks + 1;
    CHECK(validate(c));
    c.captureChunks = 100'000'000;
    CHECK(validate(c));
    c = {};
    c.playoutChunks = 100'000'000;
    CHECK(validate(c));
    c = {};
    c.playoutChunks = 100'000'000; // above the bound even though minreq <= playout holds
    c.minreqChunks = 100'000'000;
    CHECK(validate(c));
    c = {};
    c.minreqChunks = kMaxDeviceChunks;
    c.playoutChunks = kMaxDeviceChunks + 1;
    CHECK(validate(c)); // above the cap even though minreq <= playout holds
    c = {};
    c.minreqChunks = kMaxDeviceChunks + 1;
    c.playoutChunks = kMaxDeviceChunks + 1;
    CHECK(validate(c));
    c = {};
    c.maxFramesPerSlice = kMaxFramesPerSlice;
    CHECK(!validate(c));
    c.maxFramesPerSlice = kMaxFramesPerSlice + 1;
    CHECK(validate(c));
    c.maxFramesPerSlice = 0xFFFF'FFFFu;
    CHECK(validate(c));
}

void jitter() {
    const auto error = [](const JitterConfig& j) { return validate(j).value_or(""); };
    JitterConfig c;
    c.marginFromChunks = 0;
    CHECK(error(c) == "jitter marginFromChunks must be >= 1");
    c = {};
    c.maxHoleChunks = c.storeChunks + 1;
    CHECK(error(c) == "jitter maxHoleChunks must be <= storeChunks");
    c.maxHoleChunks = c.storeChunks;
    CHECK(!validate(c));
    c = {};
    c.depthLevelsChunks = {};
    CHECK(error(c) == "jitter depthLevelsChunks must not be empty");
    c = {};
    c.depthLevelsChunks.assign(kMaxDepthLevels, 0);
    for (std::uint32_t i = 0; i < kMaxDepthLevels; ++i) {
        c.depthLevelsChunks[i] = i + 1;
    }
    CHECK(!validate(c));
    c.depthLevelsChunks.push_back(kMaxDepthLevels + 1);
    CHECK(error(c) == "jitter depthLevelsChunks must have <= 16 levels");
    c = {};
    c.depthLevelsChunks = {2, 2, 4};
    CHECK(error(c) == "jitter depthLevelsChunks must be strictly increasing");
    c.depthLevelsChunks = {4, 2};
    CHECK(error(c) == "jitter depthLevelsChunks must be strictly increasing");
    c.depthLevelsChunks = {0, 2};
    CHECK(error(c) == "jitter depthLevelsChunks must be >= 1");
    c.depthLevelsChunks = {1, 2};
    c.startLevel = 1;
    CHECK(!validate(c));
    c = {};
    c.depthLevelsChunks = {2, c.storeChunks};
    c.startLevel = 0;
    c.resyncChunks = c.storeChunks + 1;
    CHECK(!validate(c));
    c.depthLevelsChunks = {2, c.storeChunks + 1};
    CHECK(error(c) == "jitter depthLevelsChunks must be <= storeChunks");
    c = {};
    c.startLevel = static_cast<std::uint32_t>(c.depthLevelsChunks.size());
    CHECK(error(c) == "jitter startLevel must be < number of depthLevelsChunks");
    c = {};
    c.startLevel = 0xFFFF'FFFFu;
    CHECK(validate(c));

    c = {};
    c.inboxChunks = 0;
    CHECK(error(c) == "jitter inboxChunks must be > 0");
    c.inboxChunks = kMaxInboxChunks;
    CHECK(!validate(c));
    c.inboxChunks = kMaxInboxChunks + 1;
    CHECK(error(c) == "jitter inboxChunks must be <= 4096");
    c = {};
    c.storeChunks = 0;
    CHECK(error(c) == "jitter storeChunks must be > 0");
    c.storeChunks = kMaxStoreChunks;
    c.resyncChunks = kMaxStoreChunks + 1;
    CHECK(!validate(c));
    c.storeChunks = kMaxStoreChunks + 1;
    CHECK(error(c) == "jitter storeChunks must be <= 4096");

    c = {};
    c.resyncChunks = 0;
    CHECK(error(c) == "jitter resyncChunks must be > 0");
    c.resyncChunks = c.depthLevelsChunks.back();
    CHECK(error(c) == "jitter resyncChunks must be > the top depth level");
    c.resyncChunks = c.depthLevelsChunks.back() + 1;
    CHECK(!validate(c));

    c = {};
    c.growLateEvents = 0;
    CHECK(error(c) == "jitter growLateEvents must be > 0");
    c.growLateEvents = kMaxGrowLateEvents;
    CHECK(!validate(c));
    c.growLateEvents = kMaxGrowLateEvents + 1;
    CHECK(error(c) == "jitter growLateEvents must be <= 64");
    c = {};
    c.growLateRunChunks = 0;
    CHECK(error(c) == "jitter growLateRunChunks must be > 0");
    c.growLateRunChunks = kMaxGrowLateRunChunks;
    CHECK(!validate(c));
    c.growLateRunChunks = kMaxGrowLateRunChunks + 1;
    CHECK(error(c) == "jitter growLateRunChunks must be <= 65535");
    c = {};
    c.shrinkAllowedLost = 0;
    CHECK(!validate(c));
    c.shrinkAllowedLost = kMaxShrinkAllowedLost;
    CHECK(!validate(c));
    c.shrinkAllowedLost = kMaxShrinkAllowedLost + 1;
    CHECK(error(c) == "jitter shrinkAllowedLost must be <= 65535");
    c = {};
    c.growWindowMs = 0;
    CHECK(error(c) == "jitter growWindowMs must be > 0");
    c.growWindowMs = kMaxGrowWindowMs;
    CHECK(!validate(c));
    c.growWindowMs = kMaxGrowWindowMs + 1;
    CHECK(error(c) == "jitter growWindowMs must be <= 60000");
    c = {};
    c.shrinkHoldMs = 0;
    CHECK(error(c) == "jitter shrinkHoldMs must be > 0");
    c.shrinkHoldMs = kMaxShrinkHoldMs;
    CHECK(!validate(c));
    c.shrinkHoldMs = kMaxShrinkHoldMs + 1;
    CHECK(error(c) == "jitter shrinkHoldMs must be <= 600000");

    c = {};
    c.shrinkMarginChunks = 0;
    CHECK(!validate(c));
    c.shrinkMarginChunks = c.depthLevelsChunks.back();
    CHECK(!validate(c));
    c.shrinkMarginChunks = c.depthLevelsChunks.back() + 1;
    CHECK(error(c) == "jitter shrinkMarginChunks must be <= the top depth level");

    c = {};
    c.depthSmoothingPulls = 0;
    CHECK(error(c) == "jitter depthSmoothingPulls must be > 0");
    c.depthSmoothingPulls = kMaxSmoothingPulls;
    CHECK(!validate(c));
    c.depthSmoothingPulls = kMaxSmoothingPulls + 1;
    CHECK(error(c) == "jitter depthSmoothingPulls must be <= 65535");
    c = {};
    c.adjustEveryPulls = 0;
    CHECK(error(c) == "jitter adjustEveryPulls must be > 0");
    c.adjustEveryPulls = kMaxAdjustEveryPulls;
    CHECK(!validate(c));
    c.adjustEveryPulls = kMaxAdjustEveryPulls + 1;
    CHECK(error(c) == "jitter adjustEveryPulls must be <= 65535");
}

// The deadband must stay under a chunk, so a one-chunk change of T is always acted on.
void bandsUnderAChunk() {
    ClientConfig client;
    client.jitter.adjustDeadbandSamples = client.audio.framesPerChunk - 1;
    CHECK(!validate(client));
    client.jitter.adjustDeadbandSamples = client.audio.framesPerChunk;
    CHECK(validate(client));
    ServerConfig server;
    server.jitter.adjustDeadbandSamples = server.audio.framesPerChunk - 1;
    CHECK(!validate(server));
    server.jitter.adjustDeadbandSamples = server.audio.framesPerChunk;
    CHECK(validate(server));
}

// resyncChunks * framesPerChunk must fit int32 (computeDistance() returns int32).
// INT32_MAX is prime, so it is hit exactly only with 1 frame per chunk.
void resyncProduct() {
    constexpr std::uint32_t kInt32Max = 0x7FFF'FFFFu;
    ClientConfig client;
    client.audio.framesPerChunk = 1;
    client.device.sampleRate = client.audio.sampleRate; // period of one chunk
    client.device.framesPerChunk = 1;
    client.jitter.adjustDeadbandSamples = 0; // the band is under a chunk
    client.jitter.resyncChunks = kInt32Max;  // product == INT32_MAX
    CHECK(!validate(client));
    client.jitter.resyncChunks = kInt32Max + 1; // product == INT32_MAX + 1
    CHECK(validate(client));
    // The largest allowed chunk: 960 * 2'236'962 = 2'147'483'520 is the last
    // product <= INT32_MAX (the next, 2'147'484'480, is over).
    client = {};
    client.audio.framesPerChunk = kMaxFrames;
    client.device.sampleRate = client.audio.sampleRate;
    client.device.framesPerChunk = kMaxFrames;
    client.jitter.resyncChunks = 2'236'962;
    CHECK(!validate(client));
    client.jitter.resyncChunks = 2'236'963;
    CHECK(validate(client));

    ServerConfig server;
    server.audio.framesPerChunk = 1;
    server.jitter.adjustDeadbandSamples = 0;
    server.jitter.resyncChunks = kInt32Max;
    CHECK(!validate(server));
    server.jitter.resyncChunks = kInt32Max + 1;
    CHECK(validate(server));
    server = {};
    server.audio.framesPerChunk = kMaxFrames;
    server.jitter.resyncChunks = 2'236'962;
    CHECK(!validate(server));
    server.jitter.resyncChunks = 2'236'963;
    CHECK(validate(server));
}

void aggregates() {
    ClientConfig client;
    client.audio.framesPerChunk = 0;
    CHECK(validate(client));
    client = {};
    client.device.playoutChunks = 0;
    CHECK(validate(client));
    client = {};
    client.jitter.inboxChunks = 0;
    CHECK(validate(client));
    client = {};
    client.statsInterval = std::chrono::seconds{0};
    CHECK(validate(client));
    client = {};
    client.rtPriorityOffset = -1;
    CHECK(validate(client));
    client = {};
    client.bindAddress.clear();
    CHECK(validate(client));
    client = {};
    client.bindAddress = "::";
    CHECK(validate(client));
    client = {};
    client.bindAddress = "127.0.0.1";
    CHECK(!validate(client));

    client = {};
    client.rtPriorityOffset = 98;
    CHECK(!validate(client));
    client.rtPriorityOffset = 99;
    CHECK(validate(client));
    client = {};
    client.jitter.resyncChunks = 100'000'000; // times framesPerChunk overflows int32
    CHECK(validate(client));
    client = {};
    client.jitter.storeChunks = 100'000'000;
    CHECK(validate(client));
    client = {};
    client.audio.framesPerChunk = 100'000'000;
    CHECK(validate(client));
    client = {};
    client.device.maxFramesPerSlice = client.device.framesPerChunk;
    CHECK(!validate(client));
    client.device.maxFramesPerSlice -= 1;
    CHECK(validate(client));

    // One device period must last exactly one chunk.
    client = {};
    client.device.framesPerChunk = 120; // 120/48000 = 2.5 ms, not 32/12000
    CHECK(validate(client));
    client.device.sampleRate = 45000; // 120/45000 == 32/12000
    CHECK(!validate(client));
    client = {};
    client.device.sampleRate = 12000;
    client.device.framesPerChunk = 32;
    CHECK(!validate(client));
    client.audio.framesPerChunk = 40;
    CHECK(validate(client));

    ServerConfig server;
    server.rtPriorityOffset = 99;
    CHECK(validate(server));
    server = {};
    server.jitter.resyncChunks = 100'000'000;
    CHECK(validate(server));
    server = {};
    server.jitter.storeChunks = 100'000'000;
    CHECK(validate(server));
    server = {};
    server.audio.sampleRate = 0;
    CHECK(validate(server));
    server = {};
    server.jitter.growLateEvents = 0;
    CHECK(validate(server));
    server = {};
    server.statsInterval = std::chrono::seconds{0};
    CHECK(validate(server));
    server = {};
    server.rtPriorityOffset = -1;
    CHECK(validate(server));
    server = {};
    server.bindAddress.clear();
    CHECK(validate(server));
    server = {};
    server.bindAddress = "::";
    CHECK(validate(server));
    server = {};
    server.bindAddress = "10.0.0.5";
    CHECK(!validate(server));
}

} // namespace

int main() {
    defaultsAreValid();
    defaultsKeepToday();
    audio();
    device();
    jitter();
    tick();
    aggregates();
    resyncProduct();
    bandsUnderAChunk();
    std::cout << "config: all passed\n";
    return 0;
}
