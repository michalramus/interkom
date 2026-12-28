#pragma once

#include "Input.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

// An Input that runs one DSP stage (Biquad, Eq, Compressor, Limiter, DspChain
// stages) over the chunks of its source. A disabled stage passes them bit-exact.
// Threads as Mixer: setConfig() on the control thread, produce() on RT.
template <class Stage>
class DspNode final : public Input {
  public:
    DspNode(Input& source, std::uint32_t sampleRate)
        : Input(source.frames()), source_(source), sampleRate_(sampleRate), chunk_(source.frames()) {}

    // Control thread. False if the stage could not publish yet; retry after a tick.
    template <class Config>
    bool setConfig(const Config& config) {
        return stage_.setConfig(config, sampleRate_);
    }

  protected:
    const std::int32_t* produce() override {
        const std::int32_t* sourceChunk = source_.pull(tick());
        std::copy(sourceChunk, sourceChunk + chunk_.size(), chunk_.begin());
        stage_.process(chunk_.data(), chunk_.size());
        return chunk_.data();
    }

  private:
    Input& source_;
    std::uint32_t sampleRate_;
    Stage stage_;
    std::vector<std::int32_t> chunk_; // RT only: the chunk handed out
};
