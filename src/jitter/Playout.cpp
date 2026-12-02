#include "jitter/Playout.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <span>

namespace {

// Index i of the first pair (i, i + 1) with the smallest |s[i + 1] - s[i]|:
// where the signal changes slowest. int64: int32 samples can differ by ~2^32.
//   s  the samples to search; with fewer than 2 there is no pair and it returns 0
std::uint16_t slowestChange(std::span<const std::int32_t> s) {
    const auto n = static_cast<std::uint16_t>(s.size()); // <= kMaxFrames + 1
    std::uint16_t best = 0;
    std::int64_t bestDiff = -1;
    for (std::uint16_t i = 0; i + 1 < n; ++i) {
        const std::int64_t diff = std::abs(std::int64_t{s[i + 1U]} - s[i]);
        if (bestDiff < 0 || diff < bestDiff) {
            best = i;
            bestDiff = diff;
        }
    }
    return best;
}

// out[0, count) from chunk[from, from + count), or zeros when it is missing.
//   chunk  the chunk's samples; nullptr writes silence
//   from   the first sample of the chunk to copy
//   count  how many samples to write; 0 writes nothing
//   out    where they go; at least count samples
void copyOrSilence(const std::int32_t* chunk, std::uint16_t from, std::uint16_t count,
                   std::int32_t* out) {
    if (chunk == nullptr) {
        std::fill_n(out, count, std::int32_t{0});
    } else {
        std::copy_n(chunk + from, count, out);
    }
}

} // namespace

void gather(const std::int32_t* first, const std::int32_t* second, std::uint16_t frames,
            std::uint16_t offset, std::span<std::int32_t> out) {
    assert(offset < frames && offset + out.size() <= 2U * frames);
    const auto count = static_cast<std::uint16_t>(out.size()); // <= 2 * frames
    const auto head = std::min<std::uint16_t>(count, static_cast<std::uint16_t>(frames - offset)); //how many from the first chunk
    copyOrSilence(first, offset, head, out.data());
    copyOrSilence(second, 0, static_cast<std::uint16_t>(count - head), out.data() + head);
}

void assemble(std::span<const std::int32_t> in, std::span<std::int32_t> out) {
    assert(in.size() + 1 >= out.size() && in.size() <= out.size() + 1);
    if (in.empty()) { // one output sample from none (frames 1, consume 0): silence, never UB
        std::fill(out.begin(), out.end(), std::int32_t{0});
        return;
    }
    if (in.size() == out.size()) {
        std::copy(in.begin(), in.end(), out.begin());
        return;
    }
    // in[0, at] is played as is; then in[at] again (repeat) or in[at + 2, end)
    // straight after it (skip).
    const std::uint16_t at = slowestChange(in);
    const auto kept = in.begin() + at + 1;
    const auto rest = out.begin() + at + 1;
    std::copy(in.begin(), kept, out.begin());
    if (in.size() < out.size()) {
        std::copy(kept - 1, in.end(), rest); // repeat the sample at the slowest change
    } else {
        std::copy(kept + 1, in.end(), rest); // skip the sample after the slowest change
    }
}
