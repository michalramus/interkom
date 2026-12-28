#pragma once

#include "audio/AudioConfig.hpp"
#include "config/ConfigReader.hpp"
#include "dsp/DspConfig.hpp"
#include "jitter/JitterBuffer.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

// The `server` block of server.hcl.
struct ServerBlock {
    std::string domainId = "default";
    std::string bindAddress = "0.0.0.0";
    std::uint32_t controlPort = 7000; // TCP protocol port
    std::uint32_t rtpPort = 5004;     // one UDP port for all clients
    std::string dbPath = "state.hcl"; // relative to the config file's directory
    std::uint32_t sessionTimeoutS = 300;
    std::uint32_t pingIntervalMs = 1000;
    std::uint32_t statsIntervalS = 1;
    std::uint32_t rtPriorityOffset = 10;
};

// A `client "<uuid>"` block.
struct ClientEntry {
    std::string id;
    std::string name;
    std::optional<std::string> link;               // forces the jitter profile
    std::vector<ConfigOverride> jitterOverrides;   // per-field changes on top of the profile
    std::vector<ConfigOverride> dspInputOverrides; // per-field changes on top of dsp.input, named by path
};

// A `group "<gid>"` block.
struct GroupEntry {
    std::string id;
    std::string name;
    std::vector<std::string> members; // client ids
};

// Everything in server.hcl.
struct ServerSettings {
    std::string sourceName;
    std::string configDir;
    ServerBlock server;
    AudioConfig audio;
    std::map<std::string, JitterConfig> jitterProfiles; // by link; a missing profile means JitterConfig defaults
    DspConfig dsp;
    std::vector<ClientEntry> clients;
    std::vector<GroupEntry> groups;
    std::map<std::string, int> lines; // source line by key, for validation errors

    const ClientEntry* findClient(const std::string& clientId) const;
    // The profile of the link, or the defaults.
    JitterConfig getJitterProfile(const std::string& link) const;
    // dbPath, resolved against the config file's directory if relative.
    std::string getDbPath() const;
};

struct ServerLoadResult {
    std::optional<ServerSettings> settings;
    std::optional<std::string> error; // `<file>:<line>: <message>`

    bool isOk() const { return settings.has_value(); }
};

class ServerConfigFile {
public:
    static ServerLoadResult loadFile(const std::string& path);
    static ServerLoadResult parse(std::string text, std::string sourceName);
};

// The first problem found, or nothing if the settings are usable.
std::optional<std::string> validate(const ServerSettings& settings);

// One group of a client's effective config.
struct GroupInfo {
    std::string id;
    std::string name;
};

// One other known client in a client's effective config.
struct ClientInfo {
    std::string id;
    std::string name;
};

// What the server tells one client (docs/protocol/commands.md, Client config keys), without group state.
struct EffectiveClientConfig {
    bool isKnown = false;
    std::string name;
    AudioConfig audio;
    JitterConfig jitter;
    std::uint32_t pingIntervalMs = 1000;
    std::vector<GroupInfo> groups;
    std::vector<ClientInfo> clients; // known clients except this one
};

// The link a client is forced to, else the one it reported, else "ethernet", picks the jitter profile.
EffectiveClientConfig resolveClientConfig(const ServerSettings& settings, const std::string& clientId,
                                          const std::string& reportedLink);

// The global input DSP with the client's per-field overrides; the global one for unknown clients.
InputDspConfig resolveClientDsp(const ServerSettings& settings, const std::string& clientId);

// A short multi-line summary: counts and each known client's effective jitter profile.
std::string describeServerSettings(const ServerSettings& settings);
