#pragma once

#include "Input.hpp"
#include "dsp/Biquad.hpp"
#include "dsp/Compressor.hpp"
#include "dsp/Eq.hpp"
#include "dsp/Limiter.hpp"

#include <cstdint>
#include <vector>

// Highpass, lowpass, eq, compressor and limiter over the chunks of a source;
// each stage is skipped when disabled, so an all-disabled chain is bit-exact.
// An output chain is the same with only the limiter enabled.
// Threads as Mixer: setConfig() on the control thread, produce() on RT; filter
// state is kept across updates.
class DspChain final : public Input {
  public:
    DspChain(Input& source, std::uint32_t sampleRate);

    // Control thread. Publishes every stage; false if some stage had no free slot
    // yet (retry after a tick, publishing again is harmless).
    bool setConfig(const InputDspConfig& config);
    bool setConfig(const OutputDspConfig& config);

  protected:
    const std::int32_t* produce() override;

  private:
    Input& source_;
    std::uint32_t sampleRate_;
    Biquad highpass_;
    Biquad lowpass_;
    Eq eq_;
    Compressor compressor_;
    Limiter limiter_;
    std::vector<std::int32_t> chunk_; // RT only: the chunk handed out
};
