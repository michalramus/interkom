#include "Subtractor.hpp"

#include "Converters.hpp"
#include "Input.hpp"

#include <cstdint>

Subtractor::Subtractor(Input* sum, Input* own)
    : Input(sum->frames()), sum_(sum), own_(own), out_(sum->frames()) {}

const std::int32_t* Subtractor::produce() {
    const std::int32_t* sum = sum_->pull(tick());
    const std::int32_t* own = own_->pull(tick());

    const std::uint32_t frames = this->frames(); // == out_.size()
    for (std::uint32_t s = 0; s < frames; ++s) {
        const std::int64_t difference = std::int64_t{sum[s]} - own[s];
        out_[s] = toInt32(difference);
    }
    return out_.data();
}
