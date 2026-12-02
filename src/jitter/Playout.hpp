#pragma once

#include <cstdint>
#include <span>

// Building one output chunk from the playout timeline. The cursor is
// sample-granular: a pull reads the samples from the cursor on, out of the
// chunk the cursor is in and, when it is not at that chunk's start, the next.
// Pure functions over caller-owned memory: they never allocate, so they are
// safe on the real-time pull path.

// Copies the timeline samples [offset, offset + out.size()) of two consecutive
// chunks of `frames` samples each, `first` (the cursor's) then `second`, into
// out. A missing chunk (nullptr) reads as zeros: silence for its part only.
// offset < frames and offset + out.size() <= 2 * frames.
//   first   the chunk the cursor is in, `frames` samples; nullptr if not queued
//   second  the chunk right after it; nullptr if not queued or not needed
//   frames  samples per chunk (AudioConfig::framesPerChunk)
//   offset  the cursor's position inside `first`, in samples
//   out     receives the samples the cursor consumes this pull; its size is
//           how many (frames - 1, frames or frames + 1)
void gather(const std::int32_t* first, const std::int32_t* second, std::uint16_t frames,
            std::uint16_t offset, std::span<std::int32_t> out);

// Exactly out.size() samples from the in.size() timeline samples the cursor
// consumes this pull; in.size() is out.size() - 1, out.size() or out.size() + 1:
//   equal       plain copy;
//   one fewer   one sample is played twice (the depth grows by a sample);
//   one more    one sample is skipped (the depth shrinks by a sample).
// The repeat or skip goes where the signal changes slowest, the first pair
// (i, i + 1) with the smallest |in[i + 1] - in[i]|: in[i] is repeated, or
// in[i + 1] skipped. Slowest change, not smallest amplitude: a sine changes
// fastest at its zero crossings and slowest at its peaks. An empty in (one output
// sample, none consumed) plays silence.
//
// Skips or repeats one sample at the slowest audio wave change to add or remove latency. 
//
//   in   the samples the cursor consumes this pull, as gather() wrote them
//   out  receives the chunk that is played; its size is frames
//   in and out must not overlap.
void assemble(std::span<const std::int32_t> in, std::span<std::int32_t> out);
