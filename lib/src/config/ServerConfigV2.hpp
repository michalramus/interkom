#pragma once

#include "audio/AudioConfig.hpp"
#include "config/ConfigReader.hpp"
#include "dsp/DspConfig.hpp"
#include "hcl/HclDocument.hpp"
#include "jitter/JitterBuffer.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// server.hcl of protocol v2: named groups and clients, clients with keys.
namespace v2 {

// The largest control frame the protocol allows, trailing LF included.
constexpr std::size_t kMaxFrameBytes = 8192;

// The `server` block of server.hcl.
struct ServerBlock {
    std::string domainId = "default";
    std::string bindAddress = "0.0.0.0";
    std::uint32_t controlPort = 7700; // UDP control port; WebSocket uses the same TCP port
    std::uint32_t rtpPort = 5004;     // one UDP port for all clients
    std::string dbPath = "state.hcl"; // relative to the config file's directory
    std::uint32_t sessionTimeoutS = 300;
    std::uint32_t pingIntervalMs = 1000;
    std::uint32_t statsIntervalS = 1;
    std::uint32_t rtPriorityOffset = 10;
    double dimDb = -12; // how much a direct talk lowers the rest of a mix
};

// A `key "<target>"` block of a client.
struct KeyEntry {
    std::string target; // group or client name
    bool autoJoin = true;
    bool autoTalk = false;
    int line = 0;
};

// A `client "<name>"` block.
struct ClientEntry {
    std::string name;
    std::string id; // lowercase uuid
    std::optional<std::string> link;               // forces the jitter profile
    std::vector<ConfigOverride> jitterOverrides;   // per-field changes on top of the profile
    std::vector<ConfigOverride> dspInputOverrides; // per-field changes on top of dsp.input, named by path
    std::vector<KeyEntry> keys;                    // display order
    int line = 0;
    int idLine = 0;
    int linkLine = 0;
    int jitterLine = 0;

    // The key with this target, or null.
    const KeyEntry* findKey(const std::string& target) const;
};

// A `group "<name>"` block.
struct GroupEntry {
    std::string name;
    int line = 0;
};

enum class TargetKind { Group, Client };

// Everything in server.hcl.
struct ServerSettings {
    std::string sourceName;
    std::string configDir;
    ServerBlock server;
    AudioConfig audio;
    std::map<std::string, JitterConfig> jitterProfiles; // by link; a missing profile means JitterConfig defaults
    DspConfig dsp;
    std::vector<GroupEntry> groups;
    std::vector<ClientEntry> clients;
    std::map<std::string, int> lines; // source line by key, for validation errors

    const ClientEntry* findClient(const std::string& name) const;
    const ClientEntry* findClientById(const std::string& clientId) const;
    // Whether the name is a group or a client, or nothing.
    std::optional<TargetKind> findTargetKind(const std::string& name) const;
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

// Escaped bytes of the client's largest possible key state frame and TALKERS frame.
std::size_t getWorstKeyStateFrameBytes(const ServerSettings& settings, const ClientEntry& client);
std::size_t getWorstTalkersFrameBytes(const ServerSettings& settings, const ClientEntry& client);

// What the server tells one client (docs/protocol/commands.md, Client config keys), without key state.
struct EffectiveClientConfig {
    bool isKnown = false;
    std::string name;
    AudioConfig audio;
    JitterConfig jitter;
    InputDspConfig dsp;
    std::uint32_t pingIntervalMs = 1000;
    std::vector<std::string> groups;  // every group, config order
    std::vector<std::string> clients; // every client except this one, config order
};

// The link a client is forced to, else the one it reported, else "ethernet", picks the jitter profile.
EffectiveClientConfig resolveClientConfig(const ServerSettings& settings, const std::string& clientId,
                                          const std::string& reportedLink);

// The global input DSP with the client's per-field overrides; the global one for unknown clients.
InputDspConfig resolveClientDsp(const ServerSettings& settings, const std::string& clientId);

// A short multi-line summary: counts and each client's effective jitter profile and keys.
std::string describeServerSettings(const ServerSettings& settings);

// Saves an edited document; replaceable in tests.
using DocumentSaveFunction = std::function<std::optional<hcl::HclError>(const hcl::HclDocument&, const std::string&)>;

// Outcome of a key edit in server.hcl.
struct KeyEditResult {
    enum class Status { Ok, NotFound, Conflict, InvalidArgument, InvalidConfig, WriteFailed };
    Status status = Status::Ok;
    std::optional<ServerSettings> settings; // the loaded edited config when Ok
    std::optional<ServerSettings> previousSettings; // the config before the edit when Ok
    std::string error; // set unless Ok; with Ok, a save problem after the file was replaced

    bool isOk() const { return status == Status::Ok; }
};

// Both redo the edit once if the file changed between load and save, then fail with InvalidConfig.
// `onLoaded` runs after each load; for tests.
// Adds `key "<target>"` to the client's block at a 1-based place among its keys, or last; then validates and saves.
KeyEditResult addConfigKey(const std::string& path, const std::string& clientName, const std::string& target,
                           std::optional<std::size_t> position, const DocumentSaveFunction& saveFunction = {},
                           const std::function<void()>& onLoaded = {});
// Removes the client's `key "<target>"` block; then validates and saves.
KeyEditResult removeConfigKey(const std::string& path, const std::string& clientName, const std::string& target,
                              const DocumentSaveFunction& saveFunction = {}, const std::function<void()>& onLoaded = {});

} // namespace v2
