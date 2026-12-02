// Assembling one output chunk from the timeline: plain copy, one sample
// repeated (depth grows) or one skipped (depth shrinks), always where the
// signal changes slowest.

#include "check.hpp"
#include "jitter/Playout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <numbers>

namespace {

void copiesWhenConsumingFrames() {
    const std::array<std::int32_t, 4> in{5, -3, 7, 1};
    std::array<std::int32_t, 4> out{};
    assemble(in, out);
    CHECK((out == std::array<std::int32_t, 4>{5, -3, 7, 1}));
}

// Consuming one sample less: one sample is played twice, the first of the
// pair that differs least (10 -> 12), so the depth grows by one sample.
void repeatsWhereChangeIsSlowest() {
    const std::array<std::int32_t, 3> in{0, 10, 12};
    std::array<std::int32_t, 4> out{};
    assemble(in, out);
    CHECK((out == std::array<std::int32_t, 4>{0, 10, 10, 12}));
}

// Consuming one sample more: the second of the pair that differs least
// (10 -> 12) is skipped, so the depth shrinks by one sample.
void skipsWhereChangeIsSlowest() {
    const std::array<std::int32_t, 5> in{0, 10, 12, 30, 40};
    std::array<std::int32_t, 4> out{};
    assemble(in, out);
    CHECK((out == std::array<std::int32_t, 4>{0, 10, 30, 40}));
}

// One period of a sine, amplitude 10000, over n samples.
template <std::uint16_t N>
std::array<std::int32_t, N> sine() {
    std::array<std::int32_t, N> s{};
    for (std::uint16_t i = 0; i < N; ++i) {
        const double phase = 2.0 * std::numbers::pi * i / N;
        s[i] = static_cast<std::int32_t>(std::lround(10000.0 * std::sin(phase)));
    }
    return s;
}

// On a sine the slowest change is at a peak, where the amplitude is largest;
// the zero crossing, smallest in amplitude, is where it changes fastest. The
// sample is repeated at a peak (40 frames, one 2.5 ms chunk at 16 kHz).
void repeatsAtPeakNotAtZeroCrossing() {
    const auto in = sine<39>();
    std::array<std::int32_t, 40> out{};
    assemble(in, out);
    std::uint16_t at = 0;
    while (at < in.size() && out[at] == in[at]) {
        ++at;
    }
    // out[at] is the first sample that differs: the repeat sits just before it.
    CHECK(at > 0 && at < in.size());
    CHECK(out[at] == in[at - 1U]);
    for (std::uint16_t i = at; i < in.size(); ++i) {
        CHECK(out[i + 1U] == in[i]);
    }
    CHECK(std::abs(in[at - 1U]) > 9900);
}

// Same for a skip: the dropped sample is at a peak.
void skipsAtPeakNotAtZeroCrossing() {
    const auto in = sine<41>();
    std::array<std::int32_t, 40> out{};
    assemble(in, out);
    std::uint16_t at = 0;
    while (at < out.size() && out[at] == in[at]) {
        ++at;
    }
    // in[at] is the skipped sample.
    CHECK(at > 0 && at < out.size());
    for (std::uint16_t i = at; i < out.size(); ++i) {
        CHECK(out[i] == in[i + 1U]);
    }
    CHECK(std::abs(in[at]) > 9900);
}

// Equal differences everywhere: the first pair wins, both ways.
void tiesPickTheFirstPair() {
    const std::array<std::int32_t, 3> shortIn{0, 5, 10};
    std::array<std::int32_t, 4> out{};
    assemble(shortIn, out);
    CHECK((out == std::array<std::int32_t, 4>{0, 0, 5, 10}));
    const std::array<std::int32_t, 5> longIn{0, 5, 10, 15, 20};
    assemble(longIn, out);
    CHECK((out == std::array<std::int32_t, 4>{0, 10, 15, 20}));
}

// A constant signal stays constant whichever sample is repeated or skipped.
void constantStaysConstant() {
    std::array<std::int32_t, 40> out{};
    std::array<std::int32_t, 39> shortIn{};
    shortIn.fill(-1234);
    assemble(shortIn, out);
    CHECK(std::all_of(out.begin(), out.end(), [](std::int32_t v) { return v == -1234; }));
    std::array<std::int32_t, 41> longIn{};
    longIn.fill(777);
    assemble(longIn, out);
    CHECK(std::all_of(out.begin(), out.end(), [](std::int32_t v) { return v == 777; }));
}

// Full-range int32 samples: the difference needs more than 32 bits.
void extremeSamplesDoNotOverflow() {
    constexpr std::int32_t lo = std::numeric_limits<std::int32_t>::min();
    constexpr std::int32_t hi = std::numeric_limits<std::int32_t>::max();
    const std::array<std::int32_t, 3> in{lo, hi, hi - 1};
    std::array<std::int32_t, 4> out{};
    assemble(in, out);
    CHECK((out == std::array<std::int32_t, 4>{lo, hi, hi, hi - 1}));
}

// The cursor's chunk and the next, 4 frames each; gather() reads the timeline
// samples [offset, offset + out.size()) across them.
constexpr std::array<std::int32_t, 4> kFirst{1, 2, 3, 4};
constexpr std::array<std::int32_t, 4> kSecond{5, 6, 7, 8};

void gathersAlignedChunk() {
    std::array<std::int32_t, 4> out{};
    gather(kFirst.data(), kSecond.data(), 4, 0, out);
    CHECK((out == kFirst));
}

// An unaligned cursor straddles the chunk boundary.
void gathersAcrossChunkBoundary() {
    std::array<std::int32_t, 4> out{};
    gather(kFirst.data(), kSecond.data(), 4, 2, out);
    CHECK((out == std::array<std::int32_t, 4>{3, 4, 5, 6}));
    std::array<std::int32_t, 5> more{}; // consuming frames + 1 from the last sample
    gather(kFirst.data(), kSecond.data(), 4, 3, more);
    CHECK((more == std::array<std::int32_t, 5>{4, 5, 6, 7, 8}));
    std::array<std::int32_t, 3> fewer{}; // consuming frames - 1
    gather(kFirst.data(), kSecond.data(), 4, 3, fewer);
    CHECK((fewer == std::array<std::int32_t, 3>{4, 5, 6}));
}

// A chunk that is not there reads as silence, for its part only.
void missingChunkIsSilence() {
    std::array<std::int32_t, 4> out{};
    out.fill(-1);
    gather(kFirst.data(), nullptr, 4, 2, out);
    CHECK((out == std::array<std::int32_t, 4>{3, 4, 0, 0}));
    out.fill(-1);
    gather(nullptr, kSecond.data(), 4, 1, out);
    CHECK((out == std::array<std::int32_t, 4>{0, 0, 0, 5}));
    out.fill(-1);
    gather(nullptr, nullptr, 4, 0, out);
    CHECK((out == std::array<std::int32_t, 4>{}));
}

} // namespace

int main() {
    copiesWhenConsumingFrames();
    repeatsWhereChangeIsSlowest();
    skipsWhereChangeIsSlowest();
    repeatsAtPeakNotAtZeroCrossing();
    skipsAtPeakNotAtZeroCrossing();
    tiesPickTheFirstPair();
    constantStaysConstant();
    extremeSamplesDoNotOverflow();
    gathersAlignedChunk();
    gathersAcrossChunkBoundary();
    missingChunkIsSilence();
    std::cout << "playout: all passed\n";
    return 0;
}
