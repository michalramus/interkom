#include "Input.hpp"

#include <cstdint>

const std::int32_t* Input::pull(std::uint64_t tick) {
    if (chunk_ == nullptr || tick != tick_) {
        tick_ = tick;
        chunk_ = produce();
    }
    return chunk_;
}
