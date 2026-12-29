#include "config/ServerConfigV2.hpp"

#include "Config.hpp"
#include "config/ConfigCommon.hpp"
#include "config/DspConfigReader.hpp"
#include "protocol/Frame.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <sstream>
#include <utility>

namespace v2 {

namespace {

using hcl::Block;
using hcl::Body;

constexpr std::size_t kMaxNameCharacters = 64;
constexpr double kMinDimDb = -60;

std::string formatLabeled(const std::string& type, const std::string& label) {
    return type + " \"" + label + "\"";
}

std::optional<std::string> checkLabelCount(const std::string& sourceName, const Block& block, std::size_t count) {
    if (block.labels.size() == count) {
        return std::nullopt;
    }
    const std::string message = count == 0 ? "block '" + block.type + "' takes no label"
                                           : "block '" + block.type + "' needs exactly one label";
    return formatConfigError(sourceName, block.line, message);
}

// The only block of this type in the body, or null; a second one is an error.
std::optional<std::string> findSingleBlock(const std::string& sourceName, const Body& body, const std::string& type,
                                           const std::string& context, const Block*& target) {
    target = nullptr;
    for (const Block* block : body.getBlocks()) {
        if (block->type != type) {
            continue;
        }
        if (target != nullptr) {
            const std::string location = context.empty() ? "" : " in " + context;
            return formatConfigError(sourceName, block->line, "duplicate block '" + type + "'" + location);
        }
        target = block;
    }
    return std::nullopt;
}

void recordLines(std::map<std::string, int>& lines, const std::string& prefix, const Block& block) {
    lines[prefix] = block.line;
    for (const hcl::Attribute* attribute : block.body.getAttributes()) {
        lines[prefix + "." + attribute->name] = attribute->line;
    }
}

std::optional<std::string> readServerBlock(const std::string& sourceName, const Block& block,
                                           ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 0)) return error;
    ServerBlock& server = settings.server;
    ConfigReader reader(sourceName, block.body, "server");
    reader.readString("domainId", server.domainId);
    reader.readString("bindAddress", server.bindAddress);
    reader.readUint("controlPort", server.controlPort);
    reader.readUint("rtpPort", server.rtpPort);
    reader.readString("dbPath", server.dbPath);
    reader.readUint("sessionTimeoutS", server.sessionTimeoutS);
    reader.readUint("pingIntervalMs", server.pingIntervalMs);
    reader.readUint("statsIntervalS", server.statsIntervalS);
    reader.readUint("rtPriorityOffset", server.rtPriorityOffset);
    reader.readNumber("dimDb", server.dimDb);
    recordLines(settings.lines, "server", block);
    return reader.finish({});
}

std::optional<std::string> readAudioBlock(const std::string& sourceName, const Block& block,
                                          ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 0)) return error;
    ConfigReader reader(sourceName, block.body, "audio");
    reader.readAll([&](std::string_view name, const hcl::Value& value) {
        return assignAudioField(settings.audio, name, value);
    });
    recordLines(settings.lines, "audio", block);
    return reader.finish({});
}

std::optional<std::string> readJitterBlock(const std::string& sourceName, const Block& block,
                                           ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    const std::string& link = block.labels[0];
    if (settings.jitterProfiles.count(link) > 0) {
        return formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("jitter", link));
    }
    JitterConfig& profile = settings.jitterProfiles[link];
    ConfigReader reader(sourceName, block.body, formatLabeled("jitter", link));
    reader.readAll([&](std::string_view name, const hcl::Value& value) {
        return assignJitterField(profile, name, value);
    });
    recordLines(settings.lines, "jitter." + link, block);
    return reader.finish({});
}

std::optional<std::string> readDspSettingsBlock(const std::string& sourceName, const Block& block,
                                                ServerSettings& settings) {
    DspBlockFields fields;
    if (auto error = readDspBlock(sourceName, block, "dsp", true, fields)) return error;
    for (const ConfigOverride& field : fields.input) {
        assignInputDspField(settings.dsp.input, field.name, field.value);
        settings.lines["dsp.input." + field.name] = field.line;
    }
    for (const ConfigOverride& field : fields.output) {
        assignOutputDspField(settings.dsp.output, field.name, field.value);
        settings.lines["dsp.output." + field.name] = field.line;
    }
    return std::nullopt;
}

std::optional<std::string> readKeyBlock(const std::string& sourceName, const std::string& clientContext,
                                        const Block& block, ClientEntry& client) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    KeyEntry key;
    key.target = block.labels[0];
    key.line = block.line;
    ConfigReader reader(sourceName, block.body, clientContext + " " + formatLabeled("key", key.target));
    reader.readBool("autoJoin", key.autoJoin);
    reader.readBool("autoTalk", key.autoTalk);
    if (auto error = reader.finish({})) return error;
    client.keys.push_back(std::move(key));
    return std::nullopt;
}

std::optional<std::string> readClientBlock(const std::string& sourceName, const Block& block,
                                           ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    ClientEntry client;
    client.name = block.labels[0];
    client.line = block.line;
    const std::string context = formatLabeled("client", client.name);
    ConfigReader reader(sourceName, block.body, context);
    reader.readString("id", client.id);
    client.id = toLowerAscii(client.id);
    if (const hcl::Attribute* idAttribute = block.body.findAttribute("id")) {
        client.idLine = idAttribute->line;
    }
    std::string link;
    reader.readString("link", link);
    if (const hcl::Attribute* linkAttribute = block.body.findAttribute("link")) {
        client.link = link;
        client.linkLine = linkAttribute->line;
    }
    const Block* jitterBlock = nullptr;
    if (auto error = findSingleBlock(sourceName, block.body, "jitter", context, jitterBlock)) return error;
    const Block* dspBlock = nullptr;
    if (auto error = findSingleBlock(sourceName, block.body, "dsp", context, dspBlock)) return error;
    if (jitterBlock != nullptr) {
        if (auto error = checkLabelCount(sourceName, *jitterBlock, 0)) return error;
        JitterConfig scratchJitter;
        ConfigReader jitterReader(sourceName, jitterBlock->body, context + " jitter");
        jitterReader.readOverrides(
            [&](std::string_view name, const hcl::Value& value) { return assignJitterField(scratchJitter, name, value); },
            client.jitterOverrides);
        if (auto error = jitterReader.finish({})) return error;
        client.jitterLine = jitterBlock->line;
    }
    if (dspBlock != nullptr) {
        DspBlockFields dspFields;
        if (auto error = readDspBlock(sourceName, *dspBlock, context + " dsp", false, dspFields)) return error;
        client.dspInputOverrides = std::move(dspFields.input);
    }
    for (const Block* keyBlock : block.body.getBlocks()) {
        if (keyBlock->type != "key") continue;
        if (auto error = readKeyBlock(sourceName, context, *keyBlock, client)) return error;
    }
    if (auto error = reader.finish({"jitter", "dsp", "key"})) return error;
    settings.clients.push_back(std::move(client));
    return std::nullopt;
}

std::optional<std::string> readGroupBlock(const std::string& sourceName, const Block& block,
                                          ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    GroupEntry group{block.labels[0], block.line};
    ConfigReader reader(sourceName, block.body, formatLabeled("group", group.name));
    if (auto error = reader.finish({})) return error;
    settings.groups.push_back(std::move(group));
    return std::nullopt;
}

std::optional<std::string> readSettings(const hcl::HclDocument& document, ServerSettings& settings) {
    const Body& root = document.getRoot();
    const std::string& sourceName = settings.sourceName;
    ConfigReader rootReader(sourceName, root, "");
    if (auto error = rootReader.finish({"server", "audio", "dsp", "jitter", "client", "group"})) return error;

    for (const std::string_view singleBlockType : {"server", "audio", "dsp"}) {
        const Block* singleBlock = nullptr;
        if (auto error = findSingleBlock(sourceName, root, std::string(singleBlockType), "", singleBlock)) return error;
        if (singleBlock == nullptr) continue;
        std::optional<std::string> error;
        if (singleBlockType == "server") error = readServerBlock(sourceName, *singleBlock, settings);
        if (singleBlockType == "audio") error = readAudioBlock(sourceName, *singleBlock, settings);
        if (singleBlockType == "dsp") error = readDspSettingsBlock(sourceName, *singleBlock, settings);
        if (error) return error;
    }
    for (const Block* block : root.getBlocks()) {
        std::optional<std::string> error;
        if (block->type == "jitter") error = readJitterBlock(sourceName, *block, settings);
        if (block->type == "client") error = readClientBlock(sourceName, *block, settings);
        if (block->type == "group") error = readGroupBlock(sourceName, *block, settings);
        if (error) return error;
    }
    return std::nullopt;
}

bool isLinkName(const std::string& link) {
    return link == "ethernet" || link == "wifi";
}

// 1 to 64 UTF-8 characters, no comma, no control characters.
bool isValidName(const std::string& name) {
    if (!protocol::isValidUtf8(name)) return false;
    const std::size_t characterCount = static_cast<std::size_t>(
        std::count_if(name.begin(), name.end(), [](char letter) { return (static_cast<unsigned char>(letter) & 0xC0) != 0x80; }));
    if (characterCount == 0 || characterCount > kMaxNameCharacters) return false;
    return std::none_of(name.begin(), name.end(), [](char letter) {
        const auto byte = static_cast<unsigned char>(letter);
        return byte == ',' || byte < 0x20 || byte == 0x7F;
    });
}

JitterConfig getEffectiveJitter(const ServerSettings& settings, const ClientEntry& client, const std::string& link) {
    JitterConfig effectiveJitter = settings.getJitterProfile(link);
    for (const ConfigOverride& override : client.jitterOverrides) {
        assignJitterField(effectiveJitter, override.name, override.value);
    }
    return effectiveJitter;
}

// The links a client may end up on: its forced one, else both.
std::vector<std::string> getPossibleLinks(const ClientEntry& client) {
    return client.link ? std::vector<std::string>{*client.link} : std::vector<std::string>{"ethernet", "wifi"};
}

// Where a DSP field value comes from: the line, and whether it is in the global dsp block.
struct DspFieldSource {
    int line = 0;
    bool isGlobal = false;
};

// The client's override of the field, else the global field.
DspFieldSource findDspFieldSource(const ServerSettings& settings, const ClientEntry& client, const std::string& field) {
    DspFieldSource source;
    for (const ConfigOverride& override : client.dspInputOverrides) {
        if (override.name == field) source.line = override.line;
    }
    const auto globalLine = settings.lines.find("dsp.input." + field);
    if (source.line == 0 && globalLine != settings.lines.end()) {
        source = {globalLine->second, true};
    }
    return source;
}

// Every group and client name with its line, in file order.
std::vector<std::pair<std::string, int>> getNamesInFileOrder(const ServerSettings& settings) {
    std::vector<std::pair<std::string, int>> namedLines;
    for (const GroupEntry& group : settings.groups) namedLines.emplace_back(group.name, group.line);
    for (const ClientEntry& client : settings.clients) namedLines.emplace_back(client.name, client.line);
    std::stable_sort(namedLines.begin(), namedLines.end(),
                     [](const auto& left, const auto& right) { return left.second < right.second; });
    return namedLines;
}

const std::string kMaxUintText = std::to_string(std::numeric_limits<std::uint32_t>::max());

// A list of the given number of uints, each at 10 digits.
std::string getMaxUintListText(std::size_t itemCount) {
    std::string listText;
    for (std::size_t index = 0; index < itemCount; ++index) {
        listText += (index == 0 ? "" : ",") + kMaxUintText;
    }
    return listText;
}

std::string joinNames(const std::vector<std::string>& names) {
    std::string joinedText;
    for (std::size_t index = 0; index < names.size(); ++index) {
        joinedText += (index == 0 ? "" : ",") + names[index];
    }
    return joinedText;
}

// The name whose escaped form is longest, empty if there is none.
std::string getLongestEscapedName(const std::vector<std::string>& names) {
    std::string longestName;
    for (const std::string& name : names) {
        if (protocol::escapeValue(name).size() > protocol::escapeValue(longestName).size()) longestName = name;
    }
    return longestName;
}

std::vector<std::string> getGroupNames(const ServerSettings& settings) {
    std::vector<std::string> groupNames;
    for (const GroupEntry& group : settings.groups) groupNames.push_back(group.name);
    return groupNames;
}

std::vector<std::string> getOtherClientNames(const ServerSettings& settings, const std::string& clientName) {
    std::vector<std::string> clientNames;
    for (const ClientEntry& other : settings.clients) {
        if (other.name != clientName) clientNames.push_back(other.name);
    }
    return clientNames;
}

protocol::Frame makeWorstFrame(std::string command, std::uint32_t commandClass, std::uint32_t commandId) {
    protocol::Frame frame;
    frame.version = 2;
    frame.frameId = std::numeric_limits<std::uint32_t>::max();
    frame.command = std::move(command);
    frame.commandClass = commandClass;
    frame.commandId = commandId;
    return frame;
}

// The largest key state frame of the client on one link: an error response to SET-LISTEN-VOLUME with an empty error text.
std::size_t getWorstKeyStateFrameBytesOnLink(const ServerSettings& settings, const ClientEntry& client,
                                             const std::string& link) {
    protocol::Frame frame = makeWorstFrame("SET-LISTEN-VOLUME", 2, 5);
    frame.responseCode = 460;
    auto& args = frame.args;
    const std::vector<std::string> groupNames = getGroupNames(settings);
    const std::vector<std::string> clientNames = getOtherClientNames(settings, client.name);
    std::vector<std::string> targetNames = groupNames;
    targetNames.insert(targetNames.end(), clientNames.begin(), clientNames.end());
    args.emplace_back("error", "");
    args.emplace_back("target", getLongestEscapedName(targetNames));
    args.emplace_back("volume", kMaxUintText);
    args.emplace_back("serverRtpPort", kMaxUintText);
    args.emplace_back("versions", kMaxUintText);
    args.emplace_back("known", "1");
    args.emplace_back("name", client.name);
    args.emplace_back("audio.sampleRate", kMaxUintText);
    args.emplace_back("audio.framesPerChunk", kMaxUintText);
    args.emplace_back("ping.intervalMs", kMaxUintText);
    for (const auto& [fieldName, fieldText] : getJitterFieldTexts(getEffectiveJitter(settings, client, link))) {
        const std::size_t itemCount = static_cast<std::size_t>(std::count(fieldText.begin(), fieldText.end(), ',')) + 1;
        args.emplace_back("jitter." + fieldName, getMaxUintListText(itemCount));
    }
    args.emplace_back("keysRev", kMaxUintText);
    args.emplace_back("keys", kMaxUintText);
    for (std::size_t index = 0; index < targetNames.size(); ++index) {
        const std::string prefix = "keys." + std::to_string(index + 1) + ".";
        args.emplace_back(prefix + "target", targetNames[index]);
        args.emplace_back(prefix + "type", index < groupNames.size() ? "group" : "client");
        args.emplace_back(prefix + "hear", "1");
        args.emplace_back(prefix + "talk", "1");
        args.emplace_back(prefix + "volume", kMaxUintText);
        args.emplace_back(prefix + "adhoc", "1");
        args.emplace_back(prefix + "autoJoin", "1");
        args.emplace_back(prefix + "autoTalk", "1");
    }
    args.emplace_back("groups", joinNames(groupNames));
    args.emplace_back("clients", joinNames(clientNames));
    return protocol::encode(frame).size();
}

ServerLoadResult loadDocumentSettings(const hcl::HclDocument& document, const std::string& path) {
    ServerLoadResult result = ServerConfigFile::parse(document.toString(), path);
    if (result.isOk()) {
        result.settings->configDir = std::filesystem::path(path).parent_path().string();
    }
    return result;
}

KeyEditResult makeEditFailure(KeyEditResult::Status status, std::string error) {
    KeyEditResult result;
    result.status = status;
    result.error = std::move(error);
    return result;
}

// The document and its validated settings, or why the file is not usable.
struct LoadedConfig {
    std::optional<hcl::HclDocument> document;
    std::optional<ServerSettings> settings;
    std::string error;
    std::size_t contentHash = 0; // of the file text as loaded
};

// The hash of the file's bytes, or nothing if it cannot be read.
std::optional<std::size_t> getFileHash(const std::string& path) {
    std::ifstream input(hcl::getPathFromUtf8(path), std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    std::ostringstream content;
    content << input.rdbuf();
    return std::hash<std::string>{}(content.str());
}

LoadedConfig loadValidConfig(const std::string& path) {
    LoadedConfig loadedConfig;
    hcl::ParseResult parsed = hcl::HclDocument::loadFile(path);
    if (!parsed.isOk()) {
        loadedConfig.error = parsed.error->message;
        return loadedConfig;
    }
    ServerLoadResult settingsResult = loadDocumentSettings(*parsed.document, path);
    if (!settingsResult.isOk()) {
        loadedConfig.error = *settingsResult.error;
        return loadedConfig;
    }
    if (auto error = validate(*settingsResult.settings)) {
        loadedConfig.error = *error;
        return loadedConfig;
    }
    loadedConfig.contentHash = std::hash<std::string>{}(parsed.document->toString());
    loadedConfig.document = std::move(parsed.document);
    loadedConfig.settings = std::move(settingsResult.settings);
    return loadedConfig;
}

// Validates the edited document and saves it over the path.
KeyEditResult saveEditedConfig(const hcl::HclDocument& document, const std::string& path,
                               const DocumentSaveFunction& saveFunction) {
    ServerLoadResult settingsResult = loadDocumentSettings(document, path);
    if (!settingsResult.isOk()) {
        return makeEditFailure(KeyEditResult::Status::InvalidConfig, *settingsResult.error);
    }
    if (auto error = validate(*settingsResult.settings)) {
        return makeEditFailure(KeyEditResult::Status::InvalidConfig, *error);
    }
    const std::optional<hcl::HclError> saveError = saveFunction ? saveFunction(document, path) : document.saveFile(path);
    if (saveError && !saveError->isFileReplaced) {
        return makeEditFailure(KeyEditResult::Status::WriteFailed, saveError->message);
    }
    KeyEditResult result;
    result.settings = std::move(settingsResult.settings);
    result.error = saveError ? saveError->message : "";
    return result;
}

// Loads the config, applies the edit and saves; if the file changed meanwhile, once more on the new content.
KeyEditResult editConfigFile(const std::string& path, const DocumentSaveFunction& saveFunction,
                             const std::function<void()>& onLoaded,
                             const std::function<std::optional<KeyEditResult>(LoadedConfig&)>& applyEdit) {
    constexpr int kMaxAttempts = 2;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        LoadedConfig loadedConfig = loadValidConfig(path);
        if (!loadedConfig.settings) return makeEditFailure(KeyEditResult::Status::InvalidConfig, loadedConfig.error);
        if (onLoaded) onLoaded();
        if (auto failure = applyEdit(loadedConfig)) return *failure;
        if (getFileHash(path) == loadedConfig.contentHash) {
            KeyEditResult result = saveEditedConfig(*loadedConfig.document, path, saveFunction);
            if (result.isOk()) result.previousSettings = std::move(loadedConfig.settings);
            return result;
        }
    }
    return makeEditFailure(KeyEditResult::Status::InvalidConfig, path + ": changed while editing");
}

} // namespace

const KeyEntry* ClientEntry::findKey(const std::string& target) const {
    for (const KeyEntry& key : keys) {
        if (key.target == target) {
            return &key;
        }
    }
    return nullptr;
}

const ClientEntry* ServerSettings::findClient(const std::string& name) const {
    for (const ClientEntry& client : clients) {
        if (client.name == name) {
            return &client;
        }
    }
    return nullptr;
}

const ClientEntry* ServerSettings::findClientById(const std::string& clientId) const {
    const std::string canonicalId = toLowerAscii(clientId);
    for (const ClientEntry& client : clients) {
        if (client.id == canonicalId) {
            return &client;
        }
    }
    return nullptr;
}

std::optional<TargetKind> ServerSettings::findTargetKind(const std::string& name) const {
    for (const GroupEntry& group : groups) {
        if (group.name == name) return TargetKind::Group;
    }
    if (findClient(name) != nullptr) return TargetKind::Client;
    return std::nullopt;
}

JitterConfig ServerSettings::getJitterProfile(const std::string& link) const {
    const auto profile = jitterProfiles.find(link);
    return profile == jitterProfiles.end() ? JitterConfig{} : profile->second;
}

std::string ServerSettings::getDbPath() const {
    const std::filesystem::path path(server.dbPath);
    if (path.is_absolute() || configDir.empty()) {
        return server.dbPath;
    }
    return (std::filesystem::path(configDir) / path).string();
}

ServerLoadResult ServerConfigFile::parse(std::string text, std::string sourceName) {
    hcl::ParseResult parsed = hcl::HclDocument::parse(std::move(text), sourceName);
    if (!parsed.isOk()) {
        return {std::nullopt, parsed.error->message};
    }
    ServerSettings settings;
    settings.sourceName = std::move(sourceName);
    if (auto error = readSettings(*parsed.document, settings)) {
        return {std::nullopt, error};
    }
    return {std::move(settings), std::nullopt};
}

ServerLoadResult ServerConfigFile::loadFile(const std::string& path) {
    hcl::ParseResult parsed = hcl::HclDocument::loadFile(path);
    if (!parsed.isOk()) {
        return {std::nullopt, parsed.error->message};
    }
    return loadDocumentSettings(*parsed.document, path);
}

std::optional<std::string> validate(const ServerSettings& settings) {
    const auto fail = [&](const std::string& key, const std::string& message) {
        const auto line = settings.lines.find(key);
        return std::optional<std::string>(
            formatSettingsError(settings.sourceName, line == settings.lines.end() ? 0 : line->second, message));
    };
    const auto failAt = [&](int line, const std::string& message) {
        return std::optional<std::string>(formatSettingsError(settings.sourceName, line, message));
    };
    const ServerBlock& server = settings.server;
    const auto isPort = [](std::uint32_t port) { return port >= 1 && port <= 65535; };
    if (server.domainId.empty()) return fail("server.domainId", "domainId must not be empty");
    if (!isPort(server.controlPort)) return fail("server.controlPort", "controlPort must be 1..65535");
    if (!isPort(server.rtpPort)) return fail("server.rtpPort", "rtpPort must be 1..65535");
    if (server.dbPath.empty()) return fail("server.dbPath", "dbPath must not be empty");
    if (server.sessionTimeoutS == 0) return fail("server.sessionTimeoutS", "sessionTimeoutS must be > 0");
    if (server.pingIntervalMs == 0) return fail("server.pingIntervalMs", "pingIntervalMs must be > 0");
    if (!(server.dimDb >= kMinDimDb && server.dimDb <= 0)) return fail("server.dimDb", "dimDb must be -60..0");

    ServerConfig commonServerConfig;
    commonServerConfig.audio = settings.audio;
    commonServerConfig.bindAddress = server.bindAddress;
    commonServerConfig.statsInterval = std::chrono::seconds(server.statsIntervalS);
    commonServerConfig.rtPriorityOffset = static_cast<int>(std::min<std::uint32_t>(server.rtPriorityOffset, 1000));
    if (auto error = validate(settings.audio)) return fail("audio", *error);
    if (auto error = validate(commonServerConfig)) return fail("server", *error);

    if (auto issue = findDspIssue(settings.dsp.input, settings.audio.sampleRate)) {
        return fail("dsp.input." + issue->field, "dsp input " + issue->field + " " + issue->message);
    }
    if (auto issue = findDspIssue(settings.dsp.output)) {
        return fail("dsp.output." + issue->field, "dsp output " + issue->field + " " + issue->message);
    }
    for (const auto& [link, profile] : settings.jitterProfiles) {
        if (!isLinkName(link)) {
            return fail("jitter." + link, "link of " + formatLabeled("jitter", link) + " must be ethernet or wifi");
        }
        ServerConfig profileConfig = commonServerConfig;
        profileConfig.jitter = profile;
        if (auto error = validate(profileConfig)) return fail("jitter." + link, formatLabeled("jitter", link) + ": " + *error);
    }

    std::vector<std::string> seenNames;
    for (const auto& [name, line] : getNamesInFileOrder(settings)) {
        if (!isValidName(name)) {
            return failAt(line, "invalid name \"" + name + "\": 1 to 64 characters, no comma or control characters");
        }
        if (std::find(seenNames.begin(), seenNames.end(), name) != seenNames.end()) {
            return failAt(line, "name \"" + name + "\" is used twice");
        }
        seenNames.push_back(name);
    }

    std::vector<std::string> seenIds;
    for (const ClientEntry& client : settings.clients) {
        const std::string context = formatLabeled("client", client.name);
        if (client.idLine == 0) return failAt(client.line, context + " needs an id");
        if (!isUuid(client.id)) return failAt(client.idLine, "id \"" + client.id + "\" of " + context + " is not a UUID");
        if (std::find(seenIds.begin(), seenIds.end(), client.id) != seenIds.end()) {
            return failAt(client.idLine, "id \"" + client.id + "\" of " + context + " is used twice");
        }
        seenIds.push_back(client.id);
        if (client.link && !isLinkName(*client.link)) {
            return failAt(client.linkLine, "link of " + context + " must be ethernet or wifi");
        }
        for (const std::string& link : getPossibleLinks(client)) {
            ServerConfig clientConfig = commonServerConfig;
            clientConfig.jitter = getEffectiveJitter(settings, client, link);
            if (auto error = validate(clientConfig)) {
                return failAt(client.jitterLine, context + " with " + formatLabeled("jitter", link) + ": " + *error);
            }
        }
        if (auto issue = findDspIssue(resolveClientDsp(settings, client.id), settings.audio.sampleRate)) {
            const DspFieldSource source = findDspFieldSource(settings, client, issue->field);
            const std::string origin = source.isGlobal ? " (from global dsp, line " + std::to_string(source.line) + ")" : "";
            return failAt(source.line, context + " dsp input " + issue->field + origin + " " + issue->message);
        }
    }

    for (const ClientEntry& client : settings.clients) {
        const std::string context = formatLabeled("client", client.name);
        std::vector<std::string> seenTargets;
        for (const KeyEntry& key : client.keys) {
            if (key.target == client.name) return failAt(key.line, context + " cannot have a key of itself");
            if (!settings.findTargetKind(key.target)) {
                return failAt(key.line, formatLabeled("key", key.target) + " of " + context + " is no group or client");
            }
            if (std::find(seenTargets.begin(), seenTargets.end(), key.target) != seenTargets.end()) {
                return failAt(key.line, "duplicate " + formatLabeled("key", key.target) + " in " + context);
            }
            seenTargets.push_back(key.target);
        }
    }

    for (const ClientEntry& client : settings.clients) {
        const std::string context = formatLabeled("client", client.name);
        const std::size_t keyStateBytes = getWorstKeyStateFrameBytes(settings, client);
        if (keyStateBytes > kMaxFrameBytes) {
            return failAt(client.line, context + ": worst-case key state frame is " + std::to_string(keyStateBytes) +
                                           " bytes, over " + std::to_string(kMaxFrameBytes));
        }
        const std::size_t talkersBytes = getWorstTalkersFrameBytes(settings, client);
        if (talkersBytes > kMaxFrameBytes) {
            return failAt(client.line, context + ": worst-case TALKERS frame is " + std::to_string(talkersBytes) +
                                           " bytes, over " + std::to_string(kMaxFrameBytes));
        }
    }
    return std::nullopt;
}

std::size_t getWorstKeyStateFrameBytes(const ServerSettings& settings, const ClientEntry& client) {
    std::size_t worstBytes = 0;
    for (const std::string& link : getPossibleLinks(client)) {
        worstBytes = std::max(worstBytes, getWorstKeyStateFrameBytesOnLink(settings, client, link));
    }
    return worstBytes;
}

std::size_t getWorstTalkersFrameBytes(const ServerSettings& settings, const ClientEntry& client) {
    protocol::Frame frame = makeWorstFrame("TALKERS", 2, 6);
    frame.args.emplace_back("talkers", kMaxUintText);
    const std::string longestGroupName = getLongestEscapedName(getGroupNames(settings));
    const std::vector<std::string> clientNames = getOtherClientNames(settings, client.name);
    for (std::size_t index = 0; index < clientNames.size(); ++index) {
        const std::string prefix = "talkers." + std::to_string(index + 1) + ".";
        frame.args.emplace_back(prefix + "name", clientNames[index]);
        if (settings.groups.empty()) {
            frame.args.emplace_back(prefix + "via", "direct");
            continue;
        }
        frame.args.emplace_back(prefix + "via", "group");
        frame.args.emplace_back(prefix + "group", longestGroupName);
    }
    return protocol::encode(frame).size();
}

EffectiveClientConfig resolveClientConfig(const ServerSettings& settings, const std::string& clientId,
                                          const std::string& reportedLink) {
    EffectiveClientConfig effectiveConfig;
    effectiveConfig.audio = settings.audio;
    effectiveConfig.pingIntervalMs = settings.server.pingIntervalMs;
    effectiveConfig.dsp = resolveClientDsp(settings, clientId);
    const ClientEntry* client = settings.findClientById(clientId);
    const std::string link = client && client->link ? *client->link : (isLinkName(reportedLink) ? reportedLink : "ethernet");
    effectiveConfig.jitter = client ? getEffectiveJitter(settings, *client, link) : settings.getJitterProfile(link);
    if (client == nullptr) {
        return effectiveConfig;
    }
    effectiveConfig.isKnown = true;
    effectiveConfig.name = client->name;
    effectiveConfig.groups = getGroupNames(settings);
    effectiveConfig.clients = getOtherClientNames(settings, client->name);
    return effectiveConfig;
}

InputDspConfig resolveClientDsp(const ServerSettings& settings, const std::string& clientId) {
    InputDspConfig effectiveDsp = settings.dsp.input;
    if (const ClientEntry* client = settings.findClientById(clientId)) {
        for (const ConfigOverride& override : client->dspInputOverrides) {
            assignInputDspField(effectiveDsp, override.name, override.value);
        }
        // A band the global block never defines starts enabled, as a new band block does there.
        for (std::size_t band = 0; band < kMaxEqBands; ++band) {
            const std::string bandPrefix = "eq.band." + std::to_string(band + 1) + ".";
            const bool isBandOverridden = std::any_of(
                client->dspInputOverrides.begin(), client->dspInputOverrides.end(),
                [&](const ConfigOverride& override) { return override.name.starts_with(bandPrefix); });
            const bool isEnabledSet = std::any_of(
                client->dspInputOverrides.begin(), client->dspInputOverrides.end(),
                [&](const ConfigOverride& override) { return override.name == bandPrefix + "enabled"; });
            if (isBandOverridden && !isEnabledSet && !settings.lines.contains("dsp.input." + bandPrefix + "enabled")) {
                effectiveDsp.eq.bands[band].enabled = true;
            }
        }
    }
    return effectiveDsp;
}

std::string describeServerSettings(const ServerSettings& settings) {
    std::ostringstream text;
    const ServerBlock& server = settings.server;
    text << "domain " << server.domainId << ", control " << server.bindAddress << ":" << server.controlPort
         << ", rtp " << server.rtpPort << ", db " << settings.getDbPath() << ", dim " << server.dimDb << " dB\n"
         << "audio " << settings.audio.sampleRate << " Hz, " << settings.audio.framesPerChunk << " frames per chunk\n"
         << "dsp input " << describeDsp(settings.dsp.input) << "; output " << describeDsp(settings.dsp.output) << "\n"
         << "groups " << settings.groups.size() << ", clients " << settings.clients.size() << "\n";
    for (const ClientEntry& client : settings.clients) {
        const std::string link = client.link.value_or("ethernet");
        const JitterConfig jitter = getEffectiveJitter(settings, client, link);
        text << "  client " << client.name << " " << client.id << " " << link << ": depthLevelsChunks";
        char separator = ' ';
        for (std::uint32_t level : jitter.depthLevelsChunks) {
            text << separator << level;
            separator = ',';
        }
        text << ", startLevel " << jitter.startLevel << ", storeChunks " << jitter.storeChunks << "\n";
        text << "    dsp input " << describeDsp(resolveClientDsp(settings, client.id)) << "\n";
        text << "    keys";
        separator = ' ';
        for (const KeyEntry& key : client.keys) {
            text << separator << key.target;
            separator = ',';
        }
        text << "\n";
    }
    return text.str();
}

KeyEditResult addConfigKey(const std::string& path, const std::string& clientName, const std::string& target,
                           std::optional<std::size_t> position, const DocumentSaveFunction& saveFunction,
                           const std::function<void()>& onLoaded) {
    using Status = KeyEditResult::Status;
    return editConfigFile(path, saveFunction, onLoaded, [&](LoadedConfig& loadedConfig) -> std::optional<KeyEditResult> {
        const ClientEntry* client = loadedConfig.settings->findClient(clientName);
        if (client == nullptr) return makeEditFailure(Status::NotFound, "no client \"" + clientName + "\"");
        if (!loadedConfig.settings->findTargetKind(target)) {
            return makeEditFailure(Status::NotFound, "no group or client \"" + target + "\"");
        }
        if (target == clientName) return makeEditFailure(Status::InvalidArgument, "a client cannot have a key of itself");
        if (client->findKey(target) != nullptr) return makeEditFailure(Status::Conflict, "already a key");
        const std::size_t keyCount = client->keys.size();
        const std::size_t keyPosition = position.value_or(keyCount + 1);
        if (keyPosition < 1 || keyPosition > keyCount + 1) {
            return makeEditFailure(Status::InvalidArgument, "position must be 1.." + std::to_string(keyCount + 1));
        }
        const hcl::BlockPath clientPath{{"client", {clientName}}};
        std::optional<hcl::HclError> editError;
        if (keyPosition == keyCount + 1) {
            editError = loadedConfig.document->addBlock(clientPath, "key", {target});
        } else {
            hcl::BlockPath siblingPath = clientPath;
            siblingPath.push_back({"key", {client->keys[keyPosition - 1].target}});
            editError = loadedConfig.document->addBlockBefore(siblingPath, "key", {target});
        }
        if (editError) return makeEditFailure(Status::InvalidConfig, editError->message);
        return std::nullopt;
    });
}

KeyEditResult removeConfigKey(const std::string& path, const std::string& clientName, const std::string& target,
                              const DocumentSaveFunction& saveFunction, const std::function<void()>& onLoaded) {
    using Status = KeyEditResult::Status;
    return editConfigFile(path, saveFunction, onLoaded, [&](LoadedConfig& loadedConfig) -> std::optional<KeyEditResult> {
        const ClientEntry* client = loadedConfig.settings->findClient(clientName);
        if (client == nullptr) return makeEditFailure(Status::NotFound, "no client \"" + clientName + "\"");
        if (client->findKey(target) == nullptr) return makeEditFailure(Status::NotFound, "not a configured key");
        if (auto editError = loadedConfig.document->removeBlock({{"client", {clientName}}, {"key", {target}}})) {
            return makeEditFailure(Status::InvalidConfig, editError->message);
        }
        return std::nullopt;
    });
}

} // namespace v2
