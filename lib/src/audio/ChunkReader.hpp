#pragma once

#include <cstdint>
#include <functional>

// Serves reads of any length from a source of fixed-size chunks; the rest of
// the last chunk is read first.
class ChunkReader {
  public:
    // Returns framesPerChunk samples, valid until the next call. Must not block.
    using Source = std::function<const std::int32_t*()>;

    ChunkReader(std::uint32_t framesPerChunk, Source source);

    // Copies the next frames samples into out, pulling chunks as needed.
    void readFrames(std::int32_t* out, std::uint32_t frames);

    // Forgets the rest of the last chunk.
    void reset();

  private:
    std::uint32_t framesPerChunk_;
    Source source_;
    const std::int32_t* chunk_ = nullptr;
    std::uint32_t offset_ = 0; // samples of chunk_ already read, <= framesPerChunk_
};
