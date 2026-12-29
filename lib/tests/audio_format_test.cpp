// Device sample formats for WASAPI: down/upmix, float/int16 conversion, frame math.

#include "audio/AudioFormat.hpp"
#include "audio/ChunkReader.hpp"
#include "check.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

template <typename T, std::size_t N>
std::vector<std::byte> toBytes(const std::array<T, N>& samples) {
    std::vector<std::byte> bytes(sizeof(T) * N);
    std::memcpy(bytes.data(), samples.data(), bytes.size());
    return bytes;
}

template <typename T, std::size_t N>
std::array<T, N> fromBytes(const std::vector<std::byte>& bytes) {
    std::array<T, N> samples{};
    std::memcpy(samples.data(), bytes.data(), sizeof(T) * N);
    return samples;
}

void bytesPerFrameCountsEveryChannel() {
    CHECK(getBytesPerFrame({.channels = 1, .sampleType = SampleType::Int16}) == 2);
    CHECK(getBytesPerFrame({.channels = 2, .sampleType = SampleType::Int16}) == 4);
    CHECK(getBytesPerFrame({.channels = 2, .sampleType = SampleType::Float32}) == 8);
}

void monoInt16PassesThrough() {
    const auto device = toBytes(std::array<std::int16_t, 3>{-32768, 0, 32767});
    std::array<std::int32_t, 3> mono{};
    downmixToMono(device.data(), 3, {.channels = 1, .sampleType = SampleType::Int16}, mono.data());
    CHECK((mono == std::array<std::int32_t, 3>{-32768, 0, 32767}));
}

void stereoInt16IsAveraged() {
    const auto device = toBytes(std::array<std::int16_t, 4>{100, 300, -32768, -32768});
    std::array<std::int32_t, 2> mono{};
    downmixToMono(device.data(), 2, {.channels = 2, .sampleType = SampleType::Int16}, mono.data());
    CHECK((mono == std::array<std::int32_t, 2>{200, -32768}));
}

void floatIsScaledAndClamped() {
    const auto device = toBytes(std::array<float, 5>{0.5F, -1.0F, 1.0F, 2.0F, -3.0F});
    std::array<std::int32_t, 5> mono{};
    downmixToMono(device.data(), 5, {.channels = 1, .sampleType = SampleType::Float32},
                  mono.data());
    CHECK((mono == std::array<std::int32_t, 5>{16384, -32768, 32767, 32767, -32768}));
}

void stereoFloatIsAveraged() {
    const auto device = toBytes(std::array<float, 2>{0.5F, 0.0F});
    std::array<std::int32_t, 1> mono{};
    downmixToMono(device.data(), 1, {.channels = 2, .sampleType = SampleType::Float32},
                  mono.data());
    CHECK(mono[0] == 8192);
}

void upmixInt16ClampsAndCopiesToEveryChannel() {
    const std::array<std::int32_t, 2> mono{100000, -7};
    std::vector<std::byte> device(2 * 2 * sizeof(std::int16_t));
    upmixFromMono(mono.data(), 2, {.channels = 2, .sampleType = SampleType::Int16}, device.data());
    CHECK((fromBytes<std::int16_t, 4>(device) ==
           std::array<std::int16_t, 4>{32767, 32767, -7, -7}));
}

void upmixFloatScales() {
    const std::array<std::int32_t, 3> mono{16384, -32768, -100000};
    std::vector<std::byte> device(3 * sizeof(float));
    upmixFromMono(mono.data(), 3, {.channels = 1, .sampleType = SampleType::Float32},
                  device.data());
    CHECK((fromBytes<float, 3>(device) == std::array<float, 3>{0.5F, -1.0F, -1.0F}));
}

void durationIsInHundredNanoseconds() {
    CHECK(getDurationHns(128, 48000) == 26667);
    CHECK(getDurationHns(480, 48000) == 100000);
    CHECK(getDurationHns(0, 48000) == 0);
}

void writableFramesNeverUnderflow() {
    CHECK(getWritableFrames(256, 100) == 156);
    CHECK(getWritableFrames(256, 256) == 0);
    CHECK(getWritableFrames(256, 300) == 0);
}

// Hands out chunk after chunk of 4 samples, each sample = chunk * 10 + index.
struct CountingSource {
    std::array<std::int32_t, 4> chunk{};
    std::int32_t nextChunk = 0;
    const std::int32_t* getChunk() {
        for (std::size_t i = 0; i < chunk.size(); ++i) {
            chunk[i] = nextChunk * 10 + static_cast<std::int32_t>(i);
        }
        ++nextChunk;
        return chunk.data();
    }
};

void chunkReaderCarriesTheRestOver() {
    CountingSource source;
    ChunkReader reader(4, [&source] { return source.getChunk(); });
    std::array<std::int32_t, 3> firstRead{};
    reader.readFrames(firstRead.data(), 3);
    CHECK((firstRead == std::array<std::int32_t, 3>{0, 1, 2}));
    std::array<std::int32_t, 6> secondRead{};
    reader.readFrames(secondRead.data(), 6);
    CHECK((secondRead == std::array<std::int32_t, 6>{3, 10, 11, 12, 13, 20}));
    CHECK(source.nextChunk == 3);
}

void chunkReaderResetDropsTheRest() {
    CountingSource source;
    ChunkReader reader(4, [&source] { return source.getChunk(); });
    std::array<std::int32_t, 1> oneFrame{};
    reader.readFrames(oneFrame.data(), 1);
    reader.reset();
    reader.readFrames(oneFrame.data(), 1);
    CHECK(oneFrame[0] == 10);
}

} // namespace

int main() {
    bytesPerFrameCountsEveryChannel();
    monoInt16PassesThrough();
    stereoInt16IsAveraged();
    floatIsScaledAndClamped();
    stereoFloatIsAveraged();
    upmixInt16ClampsAndCopiesToEveryChannel();
    upmixFloatScales();
    durationIsInHundredNanoseconds();
    writableFramesNeverUnderflow();
    chunkReaderCarriesTheRestOver();
    chunkReaderResetDropsTheRest();
    return 0;
}
