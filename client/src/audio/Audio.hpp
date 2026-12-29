#pragma once

#include "audio/AudioConfig.hpp"

#include <cstdint>
#include <functional>
#include <memory>

// Mic and Speaker. The backend (CoreAudio, PulseAudio or WASAPI) is picked at compile
// time; each lives in one file: coreaudio.cpp, pulseaudio.cpp or wasapi.cpp.

// Captures the default input device.
class Mic {
  public:
    // Runs on the audio thread, once per chunk. Must not block: copy and return.
    // The device's int16 samples arrive widened to int32 (Input.hpp).
    // frames: a CoreAudio slice (UInt32), a PulseAudio slice (<= captureChunks chunks) or a
    // WASAPI slice (<= maxFramesPerSlice frames per packet).
    using Callback = std::function<void(const std::int32_t* samples, std::uint32_t frames)>;

    Mic(const AudioConfig& audio, const DeviceConfig& device, Callback callback);
    ~Mic();
    Mic(const Mic&) = delete;
    Mic& operator=(const Mic&) = delete;

    bool start();
    void stop();
    // True once the device or stream died on its own (e.g. unplugged).
    bool hasFailed() const;

    struct Impl; // backend state; public so backend callbacks can reach it

  private:
    std::unique_ptr<Impl> impl_;
};

// Plays mono audio on the default output device. Takes Input's int32 samples
// and clamps them to the int16 range itself.
//
// The device clocks the speaker: its thread calls source once per
// framesPerChunk samples it needs, and the speaker converts that chunk straight
// into the device's buffer, which is the only copy. If the device asks for a
// different amount, the rest of the last chunk is played first.
class Speaker {
  public:
    // Runs on the audio thread. Returns framesPerChunk mono samples, valid until
    // the next call (an Input::pull() fits). Must not block.
    using Source = std::function<const std::int32_t*()>;

    Speaker(const AudioConfig& audio, const DeviceConfig& device, Source source);
    ~Speaker();
    Speaker(const Speaker&) = delete;
    Speaker& operator=(const Speaker&) = delete;

    bool start();
    void stop();
    // True once the device or stream died on its own (e.g. unplugged).
    bool hasFailed() const;

    struct Impl; // backend state; public so backend callbacks can reach it

  private:
    std::unique_ptr<Impl> impl_;
};
