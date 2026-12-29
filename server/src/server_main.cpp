// Server: every client's mic to one UDP port, a mix back to each client, driven by the v2 control protocol.
//
//   client --UDP/WS--> UdpControlServer --> ServerCommandsV2 (sessions, keys, config, alarms) --> KeyStateDb
//                                                  +--> ServerCoreV2 (sources, listeners, mixes) --> MixEngine
//   client --RTP--> RtpDemuxReceiver (one port, told apart by SSRC) --> JitterBuffer --+
//                                                                                      +--> MixEngine
//   client <--RTP-- RtpDemuxReceiver::sendTo <-- per-listener mix, limiter  <----------+
//
// The main thread runs the control io_context: control, session expiry, graph retries, config
// reloads, retired objects and the stats lines. The mix thread calls MixEngine::tick() once per chunk.
//
//   interkom-server --config <file>
//   interkom-server --check-config <file>

#include "cli.hpp"
#include "config/ServerConfigV2.hpp"
#include "server/v2/ServerAppV2.hpp"
#include "state/KeyStateDb.hpp"

#include <asio.hpp>

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>

namespace {

// Loads and validates server.hcl, or returns the error.
std::optional<std::string> loadServerSettings(const std::string& path, v2::ServerSettings& settings) {
    v2::ServerLoadResult configLoadResult = v2::ServerConfigFile::loadFile(path);
    if (!configLoadResult.isOk()) return configLoadResult.error;
    if (auto error = v2::validate(*configLoadResult.settings)) return error;
    settings = std::move(*configLoadResult.settings);
    return std::nullopt;
}

// Loads the state file named by the settings, or returns the error.
std::optional<std::string> loadKeyStateDb(const v2::ServerSettings& settings, std::optional<v2::KeyStateDb>& db) {
    v2::KeyStateLoadResult keyStateLoadResult = v2::KeyStateDb::loadFile(settings.getDbPath());
    if (!keyStateLoadResult.isOk()) return keyStateLoadResult.error;
    db = std::move(keyStateLoadResult.db);
    return std::nullopt;
}

const char* kUsage =
    "usage: interkom-server --config <file>\n"
    "       interkom-server --check-config <file>\n"
    "  --config  server.hcl; clients register over UDP (WebSocket on TCP) on its controlPort\n"
    "  --check-config <file>  validate server.hcl and state.hcl and print a summary; changes nothing\n";

} // namespace

int main(int argc, char** argv) {
    if (const auto checkPath = takeLeadingFlag(argc, argv, "--check-config")) {
        if (checkPath->error) {
            std::cerr << "usage: " << *checkPath->error << "\n";
            return EXIT_FAILURE;
        }
        v2::ServerSettings settings;
        std::optional<v2::KeyStateDb> keyStateDb;
        if (auto error = loadServerSettings(checkPath->value, settings)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        if (auto error = loadKeyStateDb(settings, keyStateDb)) {
            std::cerr << "state: " << *error << "\n";
            return EXIT_FAILURE;
        }
        std::cout << v2::describeServerSettings(settings) << v2::describeKeyStateDb(*keyStateDb);
        return EXIT_SUCCESS;
    }
    const auto configPath = takeLeadingFlag(argc, argv, "--config");
    if (!configPath || configPath->error || argc > 1) {
        std::cerr << kUsage;
        return EXIT_FAILURE;
    }
    v2::ServerSettings settings;
    std::optional<v2::KeyStateDb> keyStateDb;
    if (auto error = loadServerSettings(configPath->value, settings)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }
    if (auto error = loadKeyStateDb(settings, keyStateDb)) {
        std::cerr << "state: " << *error << "\n";
        return EXIT_FAILURE;
    }
    if (auto error = keyStateDb->cleanUp(settings)) {
        std::cerr << "state: " << *error << "\n";
        return EXIT_FAILURE;
    }

    asio::io_context controlIo;
    v2::ServerAppV2 app{controlIo, settings, *keyStateDb, v2::ServerAppV2Options{.configPath = configPath->value}};
    if (auto error = app.start()) {
        std::cerr << *error << "\n";
        return EXIT_FAILURE;
    }
    // Control stops first, then the mix thread, then RTP.
    asio::signal_set stopSignals{controlIo, SIGINT, SIGTERM};
    stopSignals.async_wait([&](const asio::error_code& signalError, int) {
        if (signalError) return;
        app.stop();
        controlIo.stop();
    });
    std::cout << "server: control " << settings.server.bindAddress << ":" << app.getControlPort() << " (udp, websocket), rtp "
              << app.getRtpPort() << " (ctrl-c to stop)" << std::endl;
    controlIo.run();
    app.stop();
    return EXIT_SUCCESS;
}
