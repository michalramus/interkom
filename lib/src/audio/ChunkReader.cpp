#include "audio/ChunkReader.hpp"

#include <algorithm>
#include <utility>

ChunkReader::ChunkReader(std::uint32_t framesPerChunk, Source source)
    : framesPerChunk_(framesPerChunk), source_(std::move(source)) {}

void ChunkReader::readFrames(std::int32_t* out, std::uint32_t frames) {
    std::uint32_t framesRead = 0;
    while (framesRead < frames) {
        if (chunk_ == nullptr || offset_ == framesPerChunk_) {
            chunk_ = source_();
            offset_ = 0;
        }
        const std::uint32_t copyCount = std::min(frames - framesRead, framesPerChunk_ - offset_);
        std::copy_n(chunk_ + offset_, copyCount, out + framesRead);
        framesRead += copyCount;
        offset_ += copyCount;
    }
}

void ChunkReader::reset() {
    chunk_ = nullptr;
    offset_ = 0;
}
