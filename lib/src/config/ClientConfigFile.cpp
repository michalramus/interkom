#include "config/ClientConfigFile.hpp"

#include "Config.hpp"
#include "config/ConfigCommon.hpp"
#include "config/ConfigReader.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>

namespace {

std::optional<std::string> readSettings(const hcl::HclDocument& document, ClientSettings& settings) {
    const hcl::Body& root = document.getRoot();
    const std::string& sourceName = settings.sourceName;
    ConfigReader rootReader(sourceName, root, "");
    if (auto error = rootReader.finish({"client", "device"})) return error;

    for (const char* type : {"client", "device"}) {
        const hcl::Block* block = nullptr;
        for (const hcl::Block* candidate : root.getBlocks()) {
            if (candidate->type != type) continue;
            if (block != nullptr) {
                return formatConfigError(sourceName, candidate->line, std::string("duplicate block '") + type + "'");
            }
            block = candidate;
        }
        if (block == nullptr) continue;
        if (!block->labels.empty()) {
            return formatConfigError(sourceName, block->line, std::string("block '") + type + "' takes no label");
        }
        ConfigReader reader(sourceName, block->body, type);
        if (std::string_view(type) == "client") {
            reader.readString("id", settings.id);
            settings.id = toLowerAscii(settings.id);
            reader.readString("link", settings.link);
            reader.readString("serverHost", settings.serverHost);
            reader.readUint("serverPort", settings.serverPort);
            reader.readUint("rtpPort", settings.rtpPort);
            reader.readBool("fixedRtpPort", settings.fixedRtpPort);
            reader.readUint("volume", settings.volume);
            reader.readUint("gain", settings.gain);
        } else {
            reader.readAll([&](std::string_view name, const hcl::Value& value) {
                return assignDeviceField(settings.device, name, value);
            });
        }
        settings.lines[type] = block->line;
        for (const hcl::Attribute* attribute : block->body.getAttributes()) {
            settings.lines[std::string(type) + "." + attribute->name] = attribute->line;
        }
        if (auto error = reader.finish({})) return error;
    }
    return std::nullopt;
}

std::string makeUuidV4() {
    std::random_device randomDevice;
    std::uint8_t bytes[16];
    for (int word = 0; word < 4; ++word) {
        const std::uint32_t randomWord = randomDevice();
        for (int part = 0; part < 4; ++part) {
            bytes[word * 4 + part] = static_cast<std::uint8_t>(randomWord >> (8 * part));
        }
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0F) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3F) | 0x80);
    char text[37];
    std::snprintf(text, sizeof(text), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", bytes[0],
                  bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8], bytes[9], bytes[10],
                  bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return text;
}

} // namespace

ClientConfigFile::LoadResult ClientConfigFile::makeLoadResult(hcl::ParseResult parsed, std::string sourceName, std::string path) {
    if (!parsed.isOk()) {
        return {std::nullopt, parsed.error->message};
    }
    ClientSettings settings;
    settings.sourceName = std::move(sourceName);
    if (auto error = readSettings(*parsed.document, settings)) {
        return {std::nullopt, error};
    }
    return {ClientConfigFile(std::move(*parsed.document), std::move(settings), std::move(path)), std::nullopt};
}

ClientConfigFile::LoadResult ClientConfigFile::parse(std::string text, std::string sourceName) {
    return makeLoadResult(hcl::HclDocument::parse(std::move(text), sourceName), sourceName, "");
}

ClientConfigFile::LoadResult ClientConfigFile::loadFile(const std::string& path) {
    return makeLoadResult(hcl::HclDocument::loadFile(path), path, path);
}

std::optional<std::string> ClientConfigFile::saveAttribute(std::string_view name, const hcl::Value& value) {
    if (path_.empty()) {
        return settings_.sourceName + ": no file to save to";
    }
    hcl::HclDocument editedDocument = document_;
    const hcl::BlockPath clientPath{{"client", {}}};
    if (editedDocument.findBody(clientPath) == nullptr) {
        if (auto error = editedDocument.addBlock({}, "client")) return error->message;
    }
    if (auto error = editedDocument.setAttribute(clientPath, name, value)) return error->message;
    if (auto error = editedDocument.saveFile(path_)) return error->message;
    document_ = std::move(editedDocument);
    return std::nullopt;
}

std::optional<std::string> ClientConfigFile::ensureClientId() {
    std::lock_guard lock{saveMutex_};
    if (!settings_.id.empty()) {
        return std::nullopt;
    }
    const std::string newId = makeUuidV4();
    if (auto error = saveAttribute("id", newId)) return error;
    settings_.id = newId;
    return std::nullopt;
}

std::optional<std::string> ClientConfigFile::saveVolume(std::uint32_t volumePercent) {
    if (volumePercent > 200) return "volume must be 0..200";
    std::lock_guard lock{saveMutex_};
    if (auto error = saveAttribute("volume", std::int64_t{volumePercent})) return error;
    settings_.volume = volumePercent;
    return std::nullopt;
}

std::optional<std::string> ClientConfigFile::saveGain(std::uint32_t gainPercent) {
    if (gainPercent > 200) return "gain must be 0..200";
    std::lock_guard lock{saveMutex_};
    if (auto error = saveAttribute("gain", std::int64_t{gainPercent})) return error;
    settings_.gain = gainPercent;
    return std::nullopt;
}

std::optional<std::string> validate(const ClientSettings& settings) {
    const auto fail = [&](const std::string& key, const std::string& message) {
        const auto line = settings.lines.find(key);
        return std::optional<std::string>(
            formatSettingsError(settings.sourceName, line == settings.lines.end() ? 0 : line->second, message));
    };
    if (!settings.id.empty() && !isUuid(settings.id)) return fail("client.id", "id \"" + settings.id + "\" is not a UUID");
    if (settings.link != "ethernet" && settings.link != "wifi") return fail("client.link", "link must be ethernet or wifi");
    if (settings.serverHost.empty()) return fail("client.serverHost", "serverHost must not be empty");
    if (settings.serverPort < 1 || settings.serverPort > 65535) return fail("client.serverPort", "serverPort must be 1..65535");
    if (settings.rtpPort > 65535) return fail("client.rtpPort", "rtpPort must be 0..65535");
    if (settings.fixedRtpPort && settings.rtpPort == 0) {
        return fail("client.fixedRtpPort", "fixedRtpPort needs rtpPort 1..65535");
    }
    if (settings.volume > 200) return fail("client.volume", "volume must be 0..200");
    if (settings.gain > 200) return fail("client.gain", "gain must be 0..200");
    if (auto error = validate(settings.device)) return fail("device", *error);
    return std::nullopt;
}

namespace {

const char* const kDefaultClientText = R"(# interkom client config; see config/client.hcl for every field.

client {
  # The client id is generated and written here on first start.
  # Host name or address of the server.
  serverHost = "intercom.local"
  # TCP port of the server's control protocol.
  serverPort = 7000
  # Speaker volume in percent, 0..200.
  volume = 100
  # Microphone gain in percent, 0..200.
  gain = 100
}
)";

} // namespace

std::optional<std::string> ClientConfigFile::createDefaultFile(const std::string& path) {
    std::error_code fileError;
    if (std::filesystem::exists(path, fileError)) return std::nullopt;
    const std::filesystem::path directory = std::filesystem::path{path}.parent_path();
    if (!directory.empty()) std::filesystem::create_directories(directory, fileError);
    if (fileError) return path + ": " + fileError.message();
    std::ofstream output{path, std::ios::binary | std::ios::trunc};
    output << kDefaultClientText;
    output.close();
    if (!output) return path + ": cannot write";
    return std::nullopt;
}
