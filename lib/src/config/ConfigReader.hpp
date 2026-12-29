#pragma once

#include "audio/AudioConfig.hpp"
#include "hcl/HclDocument.hpp"
#include "jitter/JitterBuffer.hpp"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A value from a config block that is applied later, with the line it came from.
struct ConfigOverride {
    std::string name;
    hcl::Value value;
    int line = 0;
};

// Outcome of assigning one named value to a config struct.
struct FieldAssign {
    bool isKnown = true;
    std::string typeError; // empty if the value has the right type
};

// Each sets the field of that name; an unknown name leaves isKnown false.
FieldAssign assignJitterField(JitterConfig& config, std::string_view name, const hcl::Value& value);
FieldAssign assignAudioField(AudioConfig& config, std::string_view name, const hcl::Value& value);
FieldAssign assignDeviceField(DeviceConfig& config, std::string_view name, const hcl::Value& value);
// Every JitterConfig field as name and text in struct order; lists are comma-separated.
std::vector<std::pair<std::string, std::string>> getJitterFieldTexts(const JitterConfig& config);

// Reads the attributes of one body strictly: the first problem becomes an error with file and line.
class ConfigReader {
public:
    using FieldAssigner = std::function<FieldAssign(std::string_view, const hcl::Value&)>;

    // The context names the body in errors, e.g. `jitter "wifi"`; empty for the file's top level.
    ConfigReader(std::string sourceName, const hcl::Body& body, std::string context);

    void readString(std::string_view name, std::string& target);
    void readUint(std::string_view name, std::uint32_t& target);
    void readBool(std::string_view name, bool& target);
    // An integer or a fractional number.
    void readNumber(std::string_view name, double& target);
    void readStringList(std::string_view name, std::vector<std::string>& target);
    // Hands every attribute to the assigner; names it does not know stay unread.
    void readAll(const FieldAssigner& assigner);
    // Keeps the attributes as overrides after checking them with the assigner.
    void readOverrides(const FieldAssigner& assigner, std::vector<ConfigOverride>& target);

    // Records an error at the line unless there is one already.
    void setError(int line, const std::string& message);
    // The first error; unread attributes and blocks other than the known ones count as unknown.
    std::optional<std::string> finish(std::initializer_list<std::string_view> knownBlocks);

private:
    const hcl::Attribute* findReadableAttribute(std::string_view name);

    std::string sourceName_;
    const hcl::Body& body_;
    std::string context_;
    std::set<std::string, std::less<>> readNames_;
    std::optional<std::string> error_;
};

// The attribute-level text of an error: `<source>:<line>: <message>`.
std::string formatConfigError(const std::string& sourceName, int line, const std::string& message);
