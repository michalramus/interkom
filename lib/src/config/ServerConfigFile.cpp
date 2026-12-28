#include "config/ServerConfigFile.hpp"

#include "Config.hpp"
#include "config/ConfigCommon.hpp"
#include "config/DspConfigReader.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace {

using hcl::Block;
using hcl::Body;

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

std::optional<std::string> readClientBlock(const std::string& sourceName, const Block& block,
                                           ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    ClientEntry client;
    client.id = toLowerAscii(block.labels[0]);
    if (settings.findClient(client.id) != nullptr) {
        return formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("client", client.id));
    }
    const std::string context = formatLabeled("client", client.id);
    ConfigReader reader(sourceName, block.body, context);
    reader.readString("name", client.name);
    std::string link;
    reader.readString("link", link);
    if (block.body.findAttribute("link") != nullptr) {
        client.link = link;
    }
    const Block* jitterBlock = nullptr;
    if (auto error = findSingleBlock(sourceName, block.body, "jitter", context, jitterBlock)) return error;
    const Block* dspBlock = nullptr;
    if (auto error = findSingleBlock(sourceName, block.body, "dsp", context, dspBlock)) return error;
    const std::string prefix = "client." + client.id;
    recordLines(settings.lines, prefix, block);
    if (jitterBlock != nullptr) {
        if (auto error = checkLabelCount(sourceName, *jitterBlock, 0)) return error;
        JitterConfig scratchJitter;
        ConfigReader jitterReader(sourceName, jitterBlock->body, context + " jitter");
        jitterReader.readOverrides(
            [&](std::string_view name, const hcl::Value& value) { return assignJitterField(scratchJitter, name, value); },
            client.jitterOverrides);
        if (auto error = jitterReader.finish({})) return error;
        settings.lines[prefix + ".jitter"] = jitterBlock->line;
    }
    if (dspBlock != nullptr) {
        DspBlockFields dspFields;
        if (auto error = readDspBlock(sourceName, *dspBlock, context + " dsp", false, dspFields)) return error;
        client.dspInputOverrides = std::move(dspFields.input);
        settings.lines[prefix + ".dsp"] = dspBlock->line;
    }
    if (auto error = reader.finish({"jitter", "dsp"})) return error;
    settings.clients.push_back(std::move(client));
    return std::nullopt;
}

// 1 to 32 characters of a-z 0-9 _ -, as the protocol allows.
bool isValidGroupId(const std::string& groupId) {
    if (groupId.empty() || groupId.size() > 32) return false;
    return std::all_of(groupId.begin(), groupId.end(), [](char letter) {
        return (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') || letter == '_' || letter == '-';
    });
}

std::optional<std::string> readGroupBlock(const std::string& sourceName, const Block& block,
                                          ServerSettings& settings) {
    if (auto error = checkLabelCount(sourceName, block, 1)) return error;
    GroupEntry group;
    group.id = block.labels[0];
    for (const GroupEntry& existing : settings.groups) {
        if (existing.id == group.id) {
            return formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("group", group.id));
        }
    }
    ConfigReader reader(sourceName, block.body, formatLabeled("group", group.id));
    reader.readString("name", group.name);
    reader.readStringList("members", group.members);
    for (std::string& member : group.members) {
        member = toLowerAscii(member);
    }
    recordLines(settings.lines, "group." + group.id, block);
    if (auto error = reader.finish({})) return error;
    settings.groups.push_back(std::move(group));
    return std::nullopt;
}

std::optional<std::string> readSettings(const hcl::HclDocument& document, ServerSettings& settings) {
    const Body& root = document.getRoot();
    const std::string& sourceName = settings.sourceName;
    ConfigReader rootReader(sourceName, root, "");
    if (auto error = rootReader.finish({"server", "audio", "dsp", "jitter", "client", "group"})) return error;

    for (const std::string_view singleType : {"server", "audio", "dsp"}) {
        const Block* single = nullptr;
        if (auto error = findSingleBlock(sourceName, root, std::string(singleType), "", single)) return error;
        if (single == nullptr) continue;
        std::optional<std::string> error;
        if (singleType == "server") error = readServerBlock(sourceName, *single, settings);
        if (singleType == "audio") error = readAudioBlock(sourceName, *single, settings);
        if (singleType == "dsp") error = readDspSettingsBlock(sourceName, *single, settings);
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

JitterConfig getEffectiveJitter(const ServerSettings& settings, const ClientEntry& client, const std::string& link) {
    JitterConfig effectiveJitter = settings.getJitterProfile(link);
    for (const ConfigOverride& override : client.jitterOverrides) {
        assignJitterField(effectiveJitter, override.name, override.value);
    }
    return effectiveJitter;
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

} // namespace

const ClientEntry* ServerSettings::findClient(const std::string& clientId) const {
    for (const ClientEntry& client : clients) {
        if (client.id == clientId) {
            return &client;
        }
    }
    return nullptr;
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
    ServerLoadResult result = parse(parsed.document->toString(), path);
    if (result.isOk()) {
        result.settings->configDir = std::filesystem::path(path).parent_path().string();
    }
    return result;
}

std::optional<std::string> validate(const ServerSettings& settings) {
    const auto fail = [&](const std::string& key, const std::string& message) {
        const auto line = settings.lines.find(key);
        return std::optional<std::string>(
            formatSettingsError(settings.sourceName, line == settings.lines.end() ? 0 : line->second, message));
    };
    const ServerBlock& server = settings.server;
    const auto isPort = [](std::uint32_t port) { return port >= 1 && port <= 65535; };
    if (server.domainId.empty()) return fail("server.domainId", "domainId must not be empty");
    if (!isPort(server.controlPort)) return fail("server.controlPort", "controlPort must be 1..65535");
    if (!isPort(server.rtpPort)) return fail("server.rtpPort", "rtpPort must be 1..65535");
    if (server.dbPath.empty()) return fail("server.dbPath", "dbPath must not be empty");
    if (server.sessionTimeoutS == 0) return fail("server.sessionTimeoutS", "sessionTimeoutS must be > 0");
    if (server.pingIntervalMs == 0) return fail("server.pingIntervalMs", "pingIntervalMs must be > 0");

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
    for (const ClientEntry& client : settings.clients) {
        const std::string prefix = "client." + client.id;
        if (client.id.empty()) return fail(prefix, "client id must not be empty");
        if (!isUuid(client.id)) return fail(prefix, "client id \"" + client.id + "\" is not a UUID");
        if (client.link && !isLinkName(*client.link)) {
            return fail(prefix + ".link", "link of " + formatLabeled("client", client.id) + " must be ethernet or wifi");
        }
        const std::vector<std::string> checkedLinks =
            client.link ? std::vector<std::string>{*client.link} : std::vector<std::string>{"ethernet", "wifi"};
        for (const std::string& link : checkedLinks) {
            ServerConfig clientConfig = commonServerConfig;
            clientConfig.jitter = getEffectiveJitter(settings, client, link);
            if (auto error = validate(clientConfig)) {
                return fail(prefix + ".jitter", formatLabeled("client", client.id) + " with " +
                                                    formatLabeled("jitter", link) + ": " + *error);
            }
        }
    }
    for (const ClientEntry& client : settings.clients) {
        if (auto issue = findDspIssue(resolveClientDsp(settings, client.id), settings.audio.sampleRate)) {
            const DspFieldSource source = findDspFieldSource(settings, client, issue->field);
            const std::string origin = source.isGlobal ? " (from global dsp, line " + std::to_string(source.line) + ")" : "";
            return formatSettingsError(settings.sourceName, source.line,
                                       formatLabeled("client", client.id) + " dsp input " + issue->field + origin +
                                           " " + issue->message);
        }
    }
    for (const GroupEntry& group : settings.groups) {
        const std::string prefix = "group." + group.id;
        if (group.id.empty()) return fail(prefix, "group id must not be empty");
        if (!isValidGroupId(group.id)) return fail(prefix, "invalid " + formatLabeled("group", group.id));
        for (const std::string& member : group.members) {
            if (settings.findClient(member) == nullptr) {
                return fail(prefix + ".members", "member \"" + member + "\" of " + formatLabeled("group", group.id) +
                                                     " is not a known client");
            }
        }
    }
    return std::nullopt;
}

EffectiveClientConfig resolveClientConfig(const ServerSettings& settings, const std::string& queriedClientId,
                                          const std::string& reportedLink) {
    const std::string clientId = toLowerAscii(queriedClientId);
    EffectiveClientConfig effectiveConfig;
    effectiveConfig.audio = settings.audio;
    effectiveConfig.pingIntervalMs = settings.server.pingIntervalMs;
    const ClientEntry* client = settings.findClient(clientId);
    const std::string link = client && client->link ? *client->link : (isLinkName(reportedLink) ? reportedLink : "ethernet");
    effectiveConfig.jitter = client ? getEffectiveJitter(settings, *client, link) : settings.getJitterProfile(link);
    if (client == nullptr) {
        return effectiveConfig;
    }
    effectiveConfig.isKnown = true;
    effectiveConfig.name = client->name;
    for (const GroupEntry& group : settings.groups) {
        if (std::find(group.members.begin(), group.members.end(), clientId) != group.members.end()) {
            effectiveConfig.groups.push_back({group.id, group.name});
        }
    }
    for (const ClientEntry& other : settings.clients) {
        if (other.id != clientId) {
            effectiveConfig.clients.push_back({other.id, other.name});
        }
    }
    return effectiveConfig;
}

InputDspConfig resolveClientDsp(const ServerSettings& settings, const std::string& clientId) {
    InputDspConfig effectiveDsp = settings.dsp.input;
    if (const ClientEntry* client = settings.findClient(toLowerAscii(clientId))) {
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
         << ", rtp " << server.rtpPort << ", db " << settings.getDbPath() << "\n"
         << "audio " << settings.audio.sampleRate << " Hz, " << settings.audio.framesPerChunk << " frames per chunk\n"
         << "dsp input " << describeDsp(settings.dsp.input) << "; output " << describeDsp(settings.dsp.output) << "\n"
         << "clients " << settings.clients.size() << ", groups " << settings.groups.size() << "\n";
    for (const ClientEntry& client : settings.clients) {
        const std::string link = client.link.value_or("ethernet");
        const JitterConfig jitter = getEffectiveJitter(settings, client, link);
        text << "  client " << client.id << " \"" << client.name << "\" " << link << ": depthLevelsChunks";
        char separator = ' ';
        for (std::uint32_t level : jitter.depthLevelsChunks) {
            text << separator << level;
            separator = ',';
        }
        text << ", startLevel " << jitter.startLevel << ", storeChunks " << jitter.storeChunks << "\n";
        text << "    dsp input " << describeDsp(resolveClientDsp(settings, client.id)) << "\n";
    }
    for (const GroupEntry& group : settings.groups) {
        text << "  group " << group.id << " \"" << group.name << "\": " << group.members.size() << " members\n";
    }
    return text.str();
}
