#pragma once

#include "audio/AudioConfig.hpp"

#include <cstdint>
#include <functional>

// The sound card as ClientMedia sees it: a mic that pushes and a speaker that pulls.
// The real one wraps Mic and Speaker; tests use a fake.
class AudioDevice {
  public:
    // Audio thread. Any number of int32 samples; must not block.
    using CaptureCallback = std::function<void(const std::int32_t* samples, std::uint32_t frames)>;
    // Audio thread. Returns framesPerChunk samples, valid until the next call; must not block.
    using PlaybackSource = std::function<const std::int32_t*()>;

    virtual ~AudioDevice() = default;

    // Opens capture and playback at audio's rate and chunk size; false if either fails.
    virtual bool start(const AudioConfig& audio, CaptureCallback capture,
                       PlaybackSource playback) = 0;
    // Once it returns, neither callback runs again.
    virtual void stop() = 0;
    // True once the device died on its own (e.g. unplugged); start() clears it.
    virtual bool hasFailed() const { return false; }
};
