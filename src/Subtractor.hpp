#pragma once

#include "Input.hpp"

#include <cstdint>
#include <vector>

// Mix-minus for one listener: everyone in sum except own. Both are pulled with
// the same tick, so through Input's cache the sum and own input are each
// produced once per tick however many subtractors share them. Works with any
// Input as the sum, and is exact while the sum has not saturated int32 (unreachable
// for real mixes, see the headroom note in Mixer.hpp).
// Neither pointer is owned.
class Subtractor final : public Input {
  public:
    Subtractor(Input* sum, Input* own);

  protected:
    const std::int32_t* produce() override;

  private:
    Input* sum_;
    Input* own_;
    std::vector<std::int32_t> out_;
};
