#pragma once

#include "Converters.hpp"

#include <cstdint>

// Anything that hands out one chunk of mono audio per tick: a jitter buffer, a
// mixer of other inputs. Samples are int16 values widened to int32, so sums
// carry headroom and never clip inside the graph; RtpPacketizer (or the speaker) brings
// them back to int16 on the way out.
//
// pull() returns a pointer to the chunk instead of copying it out. The memory
// belongs to the input and stays valid until the input produces again, which
// is the next tick: read it, do not keep it.
//
// pull() caches that pointer per tick, so an input shared by several mixers
// (the usual intercom case: A's jitter buffer is in B's, C's and D's mix) is
// consumed once per tick and every mixer reads the same audio. All pulls of one
// tick must come from the same thread; pull() never waits.
class Input {
  public:
    // framesPerChunk must fit uint16 (debug-asserted by narrowed()); pass a
    // validated AudioConfig's.
    explicit Input(std::uint32_t framesPerChunk) : frames_(narrowed<std::uint16_t>(framesPerChunk)) {}

    virtual ~Input() = default;
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    Input(Input&&) = delete;
    Input& operator=(Input&&) = delete;

    // Exactly frames() samples, valid until the next tick.
    const std::int32_t* pull(std::uint64_t tick);

    [[nodiscard]] std::uint16_t frames() const {
        return frames_;
    }

  protected:
    // Produces the next chunk into memory the input owns; called at most once
    // per tick.
    virtual const std::int32_t* produce() = 0;

    // The tick being produced, for inputs that pull other inputs.
    [[nodiscard]] std::uint64_t tick() const {
        return tick_;
    }

  private:
    std::uint16_t frames_; // chunk size in samples, AudioConfig::framesPerChunk
    const std::int32_t* chunk_ = nullptr; // pointer to the chunk produced for tick_
    std::uint64_t tick_ = 0; // the tick for which chunk_ was produced
};
