#include "server/ServerReloader.hpp"

#include <utility>

namespace {

constexpr std::uint32_t kConfigInvalid = 460;

// Logs one restart-only field and keeps the old value when the new one differs.
template <typename Value>
void keepField(const char* fieldName, const Value& oldValue, Value& newValue, const std::function<void(const std::string&)>& writeLog) {
    if (oldValue == newValue) return;
    writeLog(std::string("config: ") + fieldName + " requires restart, keeping the old value");
    newValue = oldValue;
}

} // namespace

ServerReloader::ServerReloader(ServerSettings& settings, StateDb& stateDb, ServerCore& core, ServerCommands& commands,
                               control::SessionRegistry& registry, control::ControlLink& link, ServerReloaderOptions options)
    : settings_(settings), stateDb_(stateDb), core_(core), commands_(commands), registry_(registry), link_(link),
      options_(std::move(options)) {
    if (!options_.writeLog) options_.writeLog = [](const std::string&) {};
}

void ServerReloader::keepRestartOnlyFields(ServerSettings& newSettings) const {
    const auto& writeLog = options_.writeLog;
    ServerBlock& newServer = newSettings.server;
    const ServerBlock& oldServer = settings_.server;
    keepField("server.domainId", oldServer.domainId, newServer.domainId, writeLog);
    keepField("server.bindAddress", oldServer.bindAddress, newServer.bindAddress, writeLog);
    keepField("server.controlPort", oldServer.controlPort, newServer.controlPort, writeLog);
    keepField("server.rtpPort", oldServer.rtpPort, newServer.rtpPort, writeLog);
    keepField("server.dbPath", oldServer.dbPath, newServer.dbPath, writeLog);
    keepField("server.sessionTimeoutS", oldServer.sessionTimeoutS, newServer.sessionTimeoutS, writeLog);
    keepField("server.statsIntervalS", oldServer.statsIntervalS, newServer.statsIntervalS, writeLog);
    keepField("server.rtPriorityOffset", oldServer.rtPriorityOffset, newServer.rtPriorityOffset, writeLog);
    keepField("audio.sampleRate", settings_.audio.sampleRate, newSettings.audio.sampleRate, writeLog);
    keepField("audio.framesPerChunk", settings_.audio.framesPerChunk, newSettings.audio.framesPerChunk, writeLog);
}

std::optional<std::string> ServerReloader::reload() {
    ServerLoadResult loaded = options_.loadSettings();
    if (!loaded.isOk()) return loaded.error;
    ServerSettings newSettings = std::move(*loaded.settings);
    if (auto error = validate(newSettings)) return error;
    keepRestartOnlyFields(newSettings);

    // Not a whole assignment: the mix thread reads audio and the startup copies of server fields.
    settings_.sourceName = std::move(newSettings.sourceName);
    settings_.configDir = std::move(newSettings.configDir);
    settings_.server.pingIntervalMs = newSettings.server.pingIntervalMs;
    settings_.jitterProfiles = std::move(newSettings.jitterProfiles);
    settings_.dsp = std::move(newSettings.dsp);
    settings_.clients = std::move(newSettings.clients);
    settings_.groups = std::move(newSettings.groups);
    settings_.lines = std::move(newSettings.lines);

    if (const auto error = stateDb_.cleanUp(settings_)) options_.writeLog("state: " + *error);
    const control::SessionRegistry::KnownChanges knownChanges = registry_.refreshKnownFlags();
    core_.onSettingsReloaded(knownChanges.becameKnown, knownChanges.becameUnknown);
    commands_.onSettingsReloaded();
    for (const control::Session& session : registry_.getSessions()) sendConfChg(session);
    options_.writeLog("config: reloaded " + settings_.sourceName);
    return std::nullopt;
}

void ServerReloader::sendConfChg(const control::Session& session) {
    if (!session.connectionId) return;
    protocol::Frame request;
    request.command = "CONF-CHG";
    request.commandClass = 3;
    request.commandId = 1;
    request.args = core_.buildClientConfigArgs(session);
    link_.sendRequest(*session.connectionId, std::move(request),
                      [this, clientId = session.clientId](std::optional<protocol::Frame> response) {
                          if (!response || *response->responseCode == protocol::code::kOk) return;
                          options_.writeLog("client " + clientId + " refused CONF-CHG: " + std::to_string(*response->responseCode));
                      });
}

std::optional<protocol::Frame> ServerReloader::onRequest(control::ConnectionId connectionId, const protocol::Frame& request) {
    if (request.commandClass != 3 || request.commandId != 2) return std::nullopt;
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session != nullptr && !session->isKnown) {
        protocol::Frame response = protocol::makeResponse(request, protocol::code::kForbidden);
        response.args.emplace_back("error", "unknown client");
        return response;
    }
    const std::optional<std::string> reloadError = reload();
    if (options_.markConfigSeen) options_.markConfigSeen();
    if (const auto& error = reloadError) {
        options_.writeLog("config: " + *error);
        protocol::Frame response = protocol::makeResponse(request, kConfigInvalid);
        response.args.emplace_back("error", *error);
        return response;
    }
    return protocol::makeResponse(request, protocol::code::kOk);
}

void ServerReloader::onTick() {
    if (!options_.hasConfigChanged || !options_.hasConfigChanged()) return;
    if (const auto error = reload()) options_.writeLog("config: " + *error);
}
