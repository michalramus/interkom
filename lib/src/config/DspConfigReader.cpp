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
bool splitPath(std::string_view path, std::string_view& pathHead, std::string_view& pathRest) {
    const std::size_t dotPosition = path.find('.');
    if (dotPosition == std::string_view::npos) {
        return false;
    }
    pathHead = path.substr(0, dotPosition);
    pathRest = path.substr(dotPosition + 1);
    return true;
}

// Band number 1..kMaxEqBands from its label, or 0.
std::size_t parseBandNumber(std::string_view bandLabel) {
    if (bandLabel.size() == 1 && bandLabel[0] >= '1' && bandLabel[0] < static_cast<char>('1' + kMaxEqBands)) {
        return static_cast<std::size_t>(bandLabel[0] - '0');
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
    if (auto readError = reader.finish({})) return readError;
    for (ConfigOverride& stageField : stageFields) {
        stageField.name = prefix + stageField.name;
        fields.push_back(std::move(stageField));
    }
    return std::nullopt;
}

std::optional<std::string> readEqBlock(const std::string& sourceName, const Block& block, const std::string& context,
                                       std::vector<ConfigOverride>& fields, bool isGlobal) {
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenLabels;
    for (const Block* bandBlock : block.body.getBlocks()) {
        if (bandBlock->type != "band") continue;
        if (bandBlock->labels.size() != 1) {
            return formatConfigError(sourceName, bandBlock->line, "block 'band' needs exactly one label");
        }
        const std::string& bandLabel = bandBlock->labels[0];
        if (parseBandNumber(bandLabel) == 0) {
            return formatConfigError(sourceName, bandBlock->line,
                                     "band label must be 1.." + std::to_string(kMaxEqBands));
        }
        if (!seenLabels.insert(bandLabel).second) {
            return formatConfigError(sourceName, bandBlock->line, "duplicate band \"" + bandLabel + "\"");
        }
        const std::string prefix = "eq.band." + bandLabel + ".";
        if (isGlobal && bandBlock->body.findAttribute("enabled") == nullptr) {
            fields.push_back({prefix + "enabled", hcl::Value(true), bandBlock->line});
        }
        const std::string bandContext = context + " band \"" + bandLabel + "\"";
        if (auto readError = readStageFields(sourceName, bandBlock->body, bandContext, prefix, false, fields)) {
            return readError;
        }
    }
    return reader.finish({"band"});
}

// Reads an `input` or `output` block: one block per stage.
std::optional<std::string> readStagesBlock(const std::string& sourceName, const Block& block,
                                           const std::string& context, bool isOutput,
                                           std::vector<ConfigOverride>& fields, bool isGlobal) {
    if (auto readError = checkNoLabel(sourceName, block)) return readError;
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenStages;
    for (const Block* stageBlock : block.body.getBlocks()) {
        const bool isKnown = stageBlock->type == "limiter" ||
                             (!isOutput && (stageBlock->type == "highpass" || stageBlock->type == "lowpass" ||
                                            stageBlock->type == "eq" || stageBlock->type == "compressor"));
        if (!isKnown) continue;
        if (!seenStages.insert(stageBlock->type).second) {
            return formatConfigError(sourceName, stageBlock->line,
                                     "duplicate block '" + stageBlock->type + "' in " + context);
        }
        if (auto readError = checkNoLabel(sourceName, *stageBlock)) return readError;
        const std::string stageContext = context + " " + stageBlock->type;
        auto readError = stageBlock->type == "eq"
                             ? readEqBlock(sourceName, *stageBlock, stageContext, fields, isGlobal)
                             : readStageFields(sourceName, stageBlock->body, stageContext, stageBlock->type + ".",
                                               isOutput, fields);
        if (readError) return readError;
    }
    return isOutput ? reader.finish({"limiter"}) : reader.finish({"highpass", "lowpass", "eq", "compressor", "limiter"});
}

} // namespace

FieldAssign assignInputDspField(InputDspConfig& config, std::string_view path, const hcl::Value& value) {
    std::string_view stageName;
    std::string_view name;
    if (!splitPath(path, stageName, name)) return {false, ""};
    if (stageName == "highpass") return assignFilterField(config.highpass, name, value);
    if (stageName == "lowpass") return assignFilterField(config.lowpass, name, value);
    if (stageName == "compressor") return assignCompressorField(config.compressor, name, value);
    if (stageName == "limiter") return assignLimiterField(config.limiter, name, value);
    std::string_view bandKey;
    std::string_view bandLabel;
    std::string_view bandFieldName;
    if (stageName == "eq" && splitPath(name, bandKey, name) && bandKey == "band" &&
        splitPath(name, bandLabel, bandFieldName)) {
        const std::size_t bandNumber = parseBandNumber(bandLabel);
        if (bandNumber > 0) return assignBandField(config.eq.bands[bandNumber - 1], bandFieldName, value);
    }
    return {false, ""};
}

FieldAssign assignOutputDspField(OutputDspConfig& config, std::string_view path, const hcl::Value& value) {
    std::string_view stageName;
    std::string_view name;
    if (!splitPath(path, stageName, name) || stageName != "limiter") return {false, ""};
    return assignLimiterField(config.limiter, name, value);
}

std::optional<std::string> readDspBlock(const std::string& sourceName, const hcl::Block& block,
                                        const std::string& context, bool isGlobal, DspBlockFields& fields) {
    if (auto readError = checkNoLabel(sourceName, block)) return readError;
    ConfigReader reader(sourceName, block.body, context);
    std::set<std::string, std::less<>> seenSides;
    for (const Block* sideBlock : block.body.getBlocks()) {
        const bool isOutput = sideBlock->type == "output";
        if (sideBlock->type != "input" && !(isOutput && isGlobal)) continue;
        if (!seenSides.insert(sideBlock->type).second) {
            return formatConfigError(sourceName, sideBlock->line,
                                     "duplicate block '" + sideBlock->type + "' in " + context);
        }
        auto readError = readStagesBlock(sourceName, *sideBlock, context + " " + sideBlock->type, isOutput,
                                     isOutput ? fields.output : fields.input, isGlobal);
        if (readError) return readError;
    }
    return isGlobal ? reader.finish({"input", "output"}) : reader.finish({"input"});
}
