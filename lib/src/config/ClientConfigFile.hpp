#pragma once

#include "audio/AudioConfig.hpp"
#include "hcl/HclDocument.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

// Everything in client.hcl.
struct ClientSettings {
    std::string sourceName;
    std::string id; // empty until ensureClientId()
    std::string link = "ethernet";
    std::string serverHost = "intercom.local";
    std::uint32_t serverPort = 7000;
    std::uint32_t rtpPort = 0; // local UDP port, 0 = any free
    bool fixedRtpPort = false; // the server sends to rtpPort instead of learning it from RTP
    std::uint32_t volume = 100; // percent
    std::uint32_t gain = 100;   // percent
    DeviceConfig device;
    std::map<std::string, int> lines; // source line by key, for validation errors
};

// The first problem found, or nothing if the settings are usable.
std::optional<std::string> validate(const ClientSettings& settings);

// A client.hcl kept as a document, so saves keep the comments.
class ClientConfigFile {
public:
    struct LoadResult;

    static LoadResult loadFile(const std::string& path);
    static LoadResult parse(std::string text, std::string sourceName);
    // Writes a client.hcl with the default values unless one exists, creating its directory; or returns the error.
    static std::optional<std::string> createDefaultFile(const std::string& path);

    ClientConfigFile(ClientConfigFile&& other) noexcept
        : document_(std::move(other.document_)), settings_(std::move(other.settings_)), path_(std::move(other.path_)) {}
    ClientConfigFile& operator=(ClientConfigFile&& other) noexcept {
        document_ = std::move(other.document_);
        settings_ = std::move(other.settings_);
        path_ = std::move(other.path_);
        return *this;
    }

    // A copy taken while no save is running.
    ClientSettings getSettings() const {
        std::lock_guard lock{saveMutex_};
        return settings_;
    }
    // Writes a new random UUID v4 as the id if there is none; does nothing otherwise.
    // ensureClientId, saveVolume and saveGain may be called from different threads.
    std::optional<std::string> ensureClientId();
    std::optional<std::string> saveVolume(std::uint32_t volumePercent);
    std::optional<std::string> saveGain(std::uint32_t gainPercent);

private:
    ClientConfigFile(hcl::HclDocument document, ClientSettings settings, std::string path)
        : document_(std::move(document)), settings_(std::move(settings)), path_(std::move(path)) {}
    static LoadResult makeLoadResult(hcl::ParseResult parsed, std::string sourceName, std::string path);
    std::optional<std::string> saveAttribute(std::string_view name, const hcl::Value& value);

    mutable std::mutex saveMutex_; // one save at a time; a move gives the new file its own mutex
    hcl::HclDocument document_;
    ClientSettings settings_;
    std::string path_; // empty if parsed from text
};

struct ClientConfigFile::LoadResult {
    std::optional<ClientConfigFile> file;
    std::optional<std::string> error; // `<file>:<line>: <message>`

    bool isOk() const { return file.has_value(); }
};
