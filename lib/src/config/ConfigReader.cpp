#include "config/ConfigReader.hpp"

#include <limits>
#include <utility>

namespace {

bool getUintValue(const hcl::Value& value, std::uint32_t& target) {
    if (!value.isInt() || value.getInt() < 0 || value.getInt() > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    target = static_cast<std::uint32_t>(value.getInt());
    return true;
}

constexpr const char* kUintText = "a non-negative integer";

template <class Config>
struct Field {
    std::string_view name;
    std::uint32_t Config::*member;
};

template <class Config, std::size_t N>
FieldAssign assignUintField(const Field<Config> (&fields)[N], Config& config, std::string_view name,
                            const hcl::Value& value) {
    for (const Field<Config>& field : fields) {
        if (field.name == name) {
            if (!getUintValue(value, config.*field.member)) {
                return {true, kUintText};
            }
            return {};
        }
    }
    return {false, ""};
}

constexpr Field<JitterConfig> kJitterFields[] = {
    {"startLevel", &JitterConfig::startLevel},
    {"inboxChunks", &JitterConfig::inboxChunks},
    {"storeChunks", &JitterConfig::storeChunks},
    {"resyncChunks", &JitterConfig::resyncChunks},
    {"growLateEvents", &JitterConfig::growLateEvents},
    {"growLateRunChunks", &JitterConfig::growLateRunChunks},
    {"growWindowMs", &JitterConfig::growWindowMs},
    {"shrinkHoldMs", &JitterConfig::shrinkHoldMs},
    {"shrinkMarginChunks", &JitterConfig::shrinkMarginChunks},
    {"shrinkAllowedLost", &JitterConfig::shrinkAllowedLost},
    {"depthSmoothingPulls", &JitterConfig::depthSmoothingPulls},
    {"adjustDeadbandSamples", &JitterConfig::adjustDeadbandSamples},
    {"adjustEveryPulls", &JitterConfig::adjustEveryPulls},
    {"marginFromChunks", &JitterConfig::marginFromChunks},
    {"maxHoleChunks", &JitterConfig::maxHoleChunks},
};

constexpr Field<AudioConfig> kAudioFields[] = {
    {"sampleRate", &AudioConfig::sampleRate},
    {"framesPerChunk", &AudioConfig::framesPerChunk},
};

constexpr Field<DeviceConfig> kDeviceFields[] = {
    {"sampleRate", &DeviceConfig::sampleRate},
    {"framesPerChunk", &DeviceConfig::framesPerChunk},
    {"playoutChunks", &DeviceConfig::playoutChunks},
    {"minreqChunks", &DeviceConfig::minreqChunks},
    {"captureChunks", &DeviceConfig::captureChunks},
    {"maxFramesPerSlice", &DeviceConfig::maxFramesPerSlice},
};

} // namespace

FieldAssign assignJitterField(JitterConfig& config, std::string_view name, const hcl::Value& value) {
    if (name == "depthLevelsChunks") {
        std::vector<std::uint32_t> levels;
        bool isValid = value.isList();
        if (isValid) {
            for (const hcl::Value& item : value.getList()) {
                std::uint32_t level = 0;
                isValid = isValid && getUintValue(item, level);
                levels.push_back(level);
            }
        }
        if (!isValid) {
            return {true, "a list of non-negative integers"};
        }
        config.depthLevelsChunks = std::move(levels);
        return {};
    }
    return assignUintField(kJitterFields, config, name, value);
}

std::vector<std::pair<std::string, std::string>> getJitterFieldTexts(const JitterConfig& config) {
    std::string levelsText;
    for (std::uint32_t level : config.depthLevelsChunks) {
        levelsText += (levelsText.empty() ? "" : ",") + std::to_string(level);
    }
    std::vector<std::pair<std::string, std::string>> fieldTexts{{"depthLevelsChunks", levelsText}};
    for (const Field<JitterConfig>& field : kJitterFields) {
        fieldTexts.emplace_back(field.name, std::to_string(config.*field.member));
    }
    return fieldTexts;
}

FieldAssign assignAudioField(AudioConfig& config, std::string_view name, const hcl::Value& value) {
    return assignUintField(kAudioFields, config, name, value);
}

FieldAssign assignDeviceField(DeviceConfig& config, std::string_view name, const hcl::Value& value) {
    return assignUintField(kDeviceFields, config, name, value);
}

std::string formatConfigError(const std::string& sourceName, int line, const std::string& message) {
    std::string text = sourceName;
    if (line > 0) {
        text += ":" + std::to_string(line);
    }
    return text + ": " + message;
}

ConfigReader::ConfigReader(std::string sourceName, const hcl::Body& body, std::string context)
    : sourceName_(std::move(sourceName)), body_(body), context_(std::move(context)) {}

void ConfigReader::setError(int line, const std::string& message) {
    if (!error_) {
        error_ = formatConfigError(sourceName_, line, message);
    }
}

const hcl::Attribute* ConfigReader::findReadableAttribute(std::string_view name) {
    const hcl::Attribute* attribute = body_.findAttribute(name);
    if (attribute == nullptr) {
        return nullptr;
    }
    readNames_.emplace(name);
    if (!attribute->value.isOk()) {
        setError(attribute->line, attribute->value.error->message);
        return nullptr;
    }
    return attribute;
}

void ConfigReader::readString(std::string_view name, std::string& target) {
    if (const hcl::Attribute* attribute = findReadableAttribute(name)) {
        if (!attribute->value.value->isString()) {
            setError(attribute->line, "attribute '" + std::string(name) + "' must be a string");
            return;
        }
        target = attribute->value.value->getString();
    }
}

void ConfigReader::readUint(std::string_view name, std::uint32_t& target) {
    if (const hcl::Attribute* attribute = findReadableAttribute(name)) {
        if (!getUintValue(*attribute->value.value, target)) {
            setError(attribute->line, "attribute '" + std::string(name) + "' must be " + kUintText);
        }
    }
}

void ConfigReader::readNumber(std::string_view name, double& target) {
    if (const hcl::Attribute* attribute = findReadableAttribute(name)) {
        if (!attribute->value.value->isNumber()) {
            setError(attribute->line, "attribute '" + std::string(name) + "' must be a number");
            return;
        }
        target = attribute->value.value->getDouble();
    }
}

void ConfigReader::readBool(std::string_view name, bool& target) {
    if (const hcl::Attribute* attribute = findReadableAttribute(name)) {
        if (!attribute->value.value->isBool()) {
            setError(attribute->line, "attribute '" + std::string(name) + "' must be true or false");
            return;
        }
        target = attribute->value.value->getBool();
    }
}

void ConfigReader::readStringList(std::string_view name, std::vector<std::string>& target) {
    const hcl::Attribute* attribute = findReadableAttribute(name);
    if (attribute == nullptr) {
        return;
    }
    const hcl::Value& value = *attribute->value.value;
    std::vector<std::string> items;
    bool isValid = value.isList();
    if (isValid) {
        for (const hcl::Value& item : value.getList()) {
            isValid = isValid && item.isString();
            if (item.isString()) {
                items.push_back(item.getString());
            }
        }
    }
    if (!isValid) {
        setError(attribute->line, "attribute '" + std::string(name) + "' must be a list of strings");
        return;
    }
    target = std::move(items);
}

void ConfigReader::readAll(const FieldAssigner& assigner) {
    for (const hcl::Attribute* attribute : body_.getAttributes()) {
        if (!attribute->value.isOk()) {
            readNames_.insert(attribute->name);
            setError(attribute->line, attribute->value.error->message);
            continue;
        }
        const FieldAssign assigned = assigner(attribute->name, *attribute->value.value);
        if (!assigned.isKnown) {
            continue;
        }
        readNames_.insert(attribute->name);
        if (!assigned.typeError.empty()) {
            setError(attribute->line, "attribute '" + attribute->name + "' must be " + assigned.typeError);
        }
    }
}

void ConfigReader::readOverrides(const FieldAssigner& assigner, std::vector<ConfigOverride>& target) {
    readAll(assigner);
    for (const hcl::Attribute* attribute : body_.getAttributes()) {
        if (attribute->value.isOk() && readNames_.count(attribute->name) > 0) {
            target.push_back({attribute->name, *attribute->value.value, attribute->line});
        }
    }
}

std::optional<std::string> ConfigReader::finish(std::initializer_list<std::string_view> knownBlocks) {
    const std::string location = context_.empty() ? "" : " in " + context_;
    std::set<std::string, std::less<>> seenNames;
    for (const hcl::BodyItem& item : body_.items) {
        if (item.isBlock()) {
            const hcl::Block& block = item.getBlock();
            bool isKnown = false;
            for (std::string_view knownBlock : knownBlocks) {
                isKnown = isKnown || knownBlock == block.type;
            }
            if (!isKnown) {
                setError(block.line, "unknown block '" + block.type + "'" + location);
            }
        } else {
            const hcl::Attribute& attribute = item.getAttribute();
            if (!seenNames.insert(attribute.name).second) {
                setError(attribute.line, "duplicate attribute '" + attribute.name + "'");
            }
            if (readNames_.count(attribute.name) == 0) {
                setError(attribute.line, "unknown attribute '" + attribute.name + "'" + location);
            }
        }
    }
    return error_;
}
