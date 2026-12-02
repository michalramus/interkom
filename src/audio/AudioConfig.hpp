#pragma once

#include <cstdint>

// Audio is mono L16 on the wire and at the devices, int32 in between
// (Input.hpp). Largest chunk the jitter buffer and sender
// hold (array sizes): 20 ms at 48 kHz, 60 ms at 16 kHz.
constexpr std::uint16_t kMaxFrames{960}; // how many samples per chunk maximally

// Config fields are uint32 so any realistic value can be assigned; validate()
// (Config.hpp) enforces the limits below, and each component narrows with an
// asserted cast. These are realistic caps, far inside every internal type.
constexpr std::uint32_t kMaxSampleRate = 192'000;    // fits the int of uvgRTP's RCC_CLOCK_RATE
constexpr std::uint32_t kMaxDeviceChunks = 64;       // playout/minreq/capture, each
constexpr std::uint32_t kMaxFramesPerSlice = 16'384; // CoreAudio

// What both ends of a stream must agree on.
struct AudioConfig {
    std::uint32_t sampleRate = 16000;

    //size of the buffer in s: framesPerChunk / sampleRate
    std::uint32_t framesPerChunk = 40; // 2.5 ms at 16 kHz; validated <= kMaxFrames
};

// Local device buffering; counts are in chunks.
struct DeviceConfig {
    // PulseAudio sizes are uint32 bytes: chunks * framesPerChunk * 2 (L16).
    // Each count is capped at kMaxDeviceChunks, so the product is at most
    // 64 * 960 * 2 = 122880 bytes, far below uint32.
    std::uint32_t playoutChunks = 2;  // PulseAudio speaker tlength
    std::uint32_t minreqChunks = 1;   // PulseAudio speaker minreq
    std::uint32_t captureChunks = 1;  // PulseAudio mic fragsize
    std::uint32_t maxFramesPerSlice = 4096; // CoreAudio
};
