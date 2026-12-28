#pragma once

#include "config/ConfigReader.hpp"
#include "dsp/DspConfig.hpp"
#include "hcl/HclDocument.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Each sets the field at a path such as `compressor.ratio` or `eq.band.2.gainDb`.
FieldAssign assignInputDspField(InputDspConfig& config, std::string_view path, const hcl::Value& value);
FieldAssign assignOutputDspField(OutputDspConfig& config, std::string_view path, const hcl::Value& value);

// The fields of a `dsp` block, named by path, in source order.
struct DspBlockFields {
    std::vector<ConfigOverride> input;
    std::vector<ConfigOverride> output;
};

// Reads a `dsp` block strictly; context names it in errors (`dsp`, `client "<id>" dsp`).
// The global block (isGlobal) may hold `output`, and a `band` block in it without `enabled` adds
// `enabled = true` at its own line.
std::optional<std::string> readDspBlock(const std::string& sourceName, const hcl::Block& block,
                                        const std::string& context, bool isGlobal, DspBlockFields& fields);
