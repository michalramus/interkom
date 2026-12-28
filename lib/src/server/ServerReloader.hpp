#pragma once

#include "config/ServerConfigFile.hpp"
#include "control/ControlServer.hpp"
#include "control/SessionRegistry.hpp"
#include "protocol/Frame.hpp"
#include "server/ServerCommands.hpp"
#include "server/ServerCore.hpp"
#include "state/StateDb.hpp"

#include <functional>
#include <optional>
#include <string>

// What ServerReloader needs from the outside world.
struct ServerReloaderOptions {
    std::function<ServerLoadResult()> loadSettings; // reads the config file
    std::function<bool()> hasConfigChanged;         // true once per file change; may be empty
    std::function<void()> markConfigSeen;           // called after a RELOAD request so the file watch skips that file; may be empty
    std::function<void(const std::string& line)> writeLog;
};

// Settings are read and replaced only on the control thread; never keep references into them across a reload.
// Replaces the settings in place when the config file changes or on RELOAD, applies them and sends CONF-CHG.
// Control thread only. Server block fields and audio.* other than pingIntervalMs need a restart and keep their values.
class ServerReloader {
public:
    ServerReloader(ServerSettings& settings, StateDb& stateDb, ServerCore& core, ServerCommands& commands,
                   control::SessionRegistry& registry, control::ControlLink& link, ServerReloaderOptions options);

    // Loads and validates the file; on success applies it and sends CONF-CHG to every session. Returns the error if invalid.
    std::optional<std::string> reload();
    // The response to RELOAD, or nothing when the request is another command.
    std::optional<protocol::Frame> onRequest(control::ConnectionId connectionId, const protocol::Frame& request);
    // Reloads when the file changed; call on every control tick.
    void onTick();

private:
    // Logs every restart-only field that differs and keeps its old value in the new settings.
    void keepRestartOnlyFields(ServerSettings& newSettings) const;
    void sendConfChg(const control::Session& session);

    ServerSettings& settings_;
    StateDb& stateDb_;
    ServerCore& core_;
    ServerCommands& commands_;
    control::SessionRegistry& registry_;
    control::ControlLink& link_;
    ServerReloaderOptions options_;
};
