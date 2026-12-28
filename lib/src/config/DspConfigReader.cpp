#include "config/DspConfigReader.hpp"

#include <set>

namespace {

using hcl::Block;

FieldAssign assignBool(bool& target, const hcl::Value& value) {
    if (!value.isBool()) {
        return {true, "true or false"};
    }
    target = value.getBool();
    return {};
}

FieldAssign assignNumber(double& target, const hcl::Value& value) {
    if (!value.isNumber()) {
        return {true, "a number"};
    }
    target = value.getDouble();
    return {};
}

FieldAssign assignFilterField(FilterConfig& filter, std::string_view name, const hcl::Value& value) {
    if (name == "enabled") return assignBool(filter.enabled, value);
    if (name == "frequencyHz") return assignNumber(filter.frequencyHz, value);
    return {false, ""};
}

FieldAssign assignBandField(BiquadConfig& band, std::string_view name, const hcl::Value& value) {
    if (name == "enabled") return assignBool(band.enabled, value);
    if (name == "frequencyHz") return assignNumber(band.frequencyHz, value);
    if (name == "gainDb") return assignNumber(band.gainDb, value);
    if (name == "q") return assignNumber(band.q, value);
    if (name == "type") {
        if (!value.isString() || !parseBiquadType(value.getString(), band.type)) {
            return {true, "one of highpass, lowpass, peaking, lowShelf, highShelf"};
        }
        return {};
    }
    return {false, ""};
}

FieldAssign assignCompressorField(CompressorConfig& compressor, std::string_view name, const hcl::Value& value) {
    if (name == "enabled") return assignBool(compressor.enabled, value);
    if (name == "thresholdDb") return assignNumber(compressor.thresholdDb, value);
    if (name == "ratio") return assignNumber(compressor.ratio, value);
    if (name == "attackMs") return assignNumber(compressor.attackMs, value);
    if (name == "releaseMs") return assignNumber(compressor.releaseMs, value);
    if (name == "makeupDb") return assignNumber(compressor.makeupDb, value);
    if (name == "kneeDb") return assignNumber(compressor.kneeDb, value);
    return {false, ""};
}

FieldAssign assignLimiterField(LimiterConfig& limiter, std::string_view name, const hcl::Value& value) {
    if (name == "enabled") return assignBool(limiter.enabled, value);
    if (name == "ceilingDb") return assignNumber(limiter.ceilingDb, value);
    if (name == "releaseMs") return assignNumber(limiter.releaseMs, value);
    return {false, ""};
}

// Splits `stage.rest` at the first dot; false if there is none.
bool splitPath(std::string_view path, std::string_view& head, std::string_view& rest) {
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        return false;
    }
    head = path.substr(0, dot);
    rest = path.substr(dot + 1);
    return true;
}

// Band number 1..kMaxEqBands from its label, or 0.
std::size_t parseBandNumber(std::string_view label) {
    if (label.size() == 1 && label[0] >= '1' && label[0] < static_cast<char>('1' + kMaxEqBands)) {
        return static_cast<std::size_t>(label[0] - '0');
    }
    return 0;
}

std::optional<std::string> checkNoLabel(const std::string& sourceName, const Block& block) {
    if (block.labels.empty()) {
        return std::nullopt;
    }
    return formatConfigError(sourceName, block.line, "block '" + block.type + "' takes no label");
}

// Reads the attributes of one stage body as fields named prefix + attribute.
std::optional<std::string> readStageFields(const std::string& sourceName, const hcl::Body& body,
                                           const std::string& context, const std::string& prefix, bool isOutput,
                                           std::vector<ConfigOverride>& fields) {
    ConfigReader reader(sourceName, body, context);
    InputDspConfig scratchInput;
    OutputDspConfig scratchOutput;
    std::vector<ConfigOverride> stageFields;
    reader.readOverrides(
        [&](std::string_view name, const hcl::Value& value) {
            const std::string path = prefix + std::string(name);
            return isOutput ? assignOutputDspField(scratchOutput, path, value)
                            : assignInputDspField(scratchInput, path, value);
        },
        stageFields);
    if (auto error = reader.finish({})) return error;
    for (ConfigOverride& field : stageFields) {
        field.name = prefix + field.name;
        fields.push_back(std::move(field));
    }
    return std::nullopt;
}

std::optional<std::string> readEqBlock(const std::string& sourceName, const Block& block, const std::string& context,
                                       std::vector<ConfigOverride>& fields, bool isGlobal) {
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenLabels;
    for (const Block* band : block.body.getBlocks()) {
        if (band->type != "band") continue;
        if (band->labels.size() != 1) {
            return formatConfigError(sourceName, band->line, "block 'band' needs exactly one label");
        }
        const std::string& label = band->labels[0];
        if (parseBandNumber(label) == 0) {
            return formatConfigError(sourceName, band->line,
                                     "band label must be 1.." + std::to_string(kMaxEqBands));
        }
        if (!seenLabels.insert(label).second) {
            return formatConfigError(sourceName, band->line, "duplicate band \"" + label + "\"");
        }
        const std::string prefix = "eq.band." + label + ".";
        if (isGlobal && band->body.findAttribute("enabled") == nullptr) {
            fields.push_back({prefix + "enabled", hcl::Value(true), band->line});
        }
        const std::string bandContext = context + " band \"" + label + "\"";
        if (auto error = readStageFields(sourceName, band->body, bandContext, prefix, false, fields)) return error;
    }
    return reader.finish({"band"});
}

// Reads an `input` or `output` block: one block per stage.
std::optional<std::string> readStagesBlock(const std::string& sourceName, const Block& block,
                                           const std::string& context, bool isOutput,
                                           std::vector<ConfigOverride>& fields, bool isGlobal) {
    if (auto error = checkNoLabel(sourceName, block)) return error;
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenStages;
    for (const Block* stage : block.body.getBlocks()) {
        const bool isKnown = stage->type == "limiter" ||
                             (!isOutput && (stage->type == "highpass" || stage->type == "lowpass" ||
                                            stage->type == "eq" || stage->type == "compressor"));
        if (!isKnown) continue;
        if (!seenStages.insert(stage->type).second) {
            return formatConfigError(sourceName, stage->line, "duplicate block '" + stage->type + "' in " + context);
        }
        if (auto error = checkNoLabel(sourceName, *stage)) return error;
        const std::string stageContext = context + " " + stage->type;
        auto error = stage->type == "eq"
                         ? readEqBlock(sourceName, *stage, stageContext, fields, isGlobal)
                         : readStageFields(sourceName, stage->body, stageContext, stage->type + ".", isOutput, fields);
        if (error) return error;
    }
    return isOutput ? reader.finish({"limiter"}) : reader.finish({"highpass", "lowpass", "eq", "compressor", "limiter"});
}

} // namespace

FieldAssign assignInputDspField(InputDspConfig& config, std::string_view path, const hcl::Value& value) {
    std::string_view stage;
    std::string_view name;
    if (!splitPath(path, stage, name)) return {false, ""};
    if (stage == "highpass") return assignFilterField(config.highpass, name, value);
    if (stage == "lowpass") return assignFilterField(config.lowpass, name, value);
    if (stage == "compressor") return assignCompressorField(config.compressor, name, value);
    if (stage == "limiter") return assignLimiterField(config.limiter, name, value);
    std::string_view band;
    std::string_view label;
    std::string_view field;
    if (stage == "eq" && splitPath(name, band, name) && band == "band" && splitPath(name, label, field)) {
        const std::size_t bandNumber = parseBandNumber(label);
        if (bandNumber > 0) return assignBandField(config.eq.bands[bandNumber - 1], field, value);
    }
    return {false, ""};
}

FieldAssign assignOutputDspField(OutputDspConfig& config, std::string_view path, const hcl::Value& value) {
    std::string_view stage;
    std::string_view name;
    if (!splitPath(path, stage, name) || stage != "limiter") return {false, ""};
    return assignLimiterField(config.limiter, name, value);
}

std::optional<std::string> readDspBlock(const std::string& sourceName, const hcl::Block& block,
                                        const std::string& context, bool isGlobal, DspBlockFields& fields) {
    if (auto error = checkNoLabel(sourceName, block)) return error;
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenSides;
    for (const Block* side : block.body.getBlocks()) {
        const bool isOutput = side->type == "output";
        if (side->type != "input" && !(isOutput && isGlobal)) continue;
        if (!seenSides.insert(side->type).second) {
            return formatConfigError(sourceName, side->line, "duplicate block '" + side->type + "' in " + context);
        }
        auto error = readStagesBlock(sourceName, *side, context + " " + side->type, isOutput,
                                     isOutput ? fields.output : fields.input, isGlobal);
        if (error) return error;
    }
    return isGlobal ? reader.finish({"input", "output"}) : reader.finish({"input"});
}
