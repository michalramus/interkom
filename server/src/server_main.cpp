// Server: every client's mic to one UDP port, a mix back to each client, driven by the session protocol.
//
//   client --TCP--> ControlServer --> ServerProtocol (REGISTER, PING, BYE) --> ServerCore --> MixEngine
//                             +--> ServerCommands (MUTE, DEAF, SEND-TO, ALARM) --> StateDb, ServerCore
//   client --RTP--> RtpDemuxReceiver (one port, told apart by SSRC) --> JitterBuffer --+
//                                                                                      +--> MixEngine
//   client <--RTP-- RtpDemuxReceiver::sendTo <-- per-listener mix, limiter  <----------+
//
// The main thread runs the control io_context: TCP, session expiry, graph retries, retired
// objects and the stats line. The mix thread paces itself on absolute steady_clock deadlines
// and calls MixEngine::tick() once per chunk. Everything else comes from server.hcl and state.hcl.
//
//   interkom-server --config <file>
//   interkom-server --check-config <file>

#include "Clock.hpp"
#include "cli.hpp"
#include "config/ConfigWatcher.hpp"
#include "config/ServerConfigFile.hpp"
#include "jitter/JitterBuffer.hpp"
#include "state/StateDb.hpp"
#include "mix/MixEngine.hpp"
#include "rtp/RtpDemuxReceiver.hpp"
#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "server/ServerControlHandler.hpp"
#include "server/ServerCore.hpp"
#include "mix/Mixer.hpp"
#include "server/ServerReloader.hpp"
#include "ThreadPriority.hpp"

#include <asio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

namespace {

// Loads and validates server.hcl, or returns the error.
std::optional<std::string> loadServerSettings(const std::string& path, ServerSettings& settings) {
    ServerLoadResult loaded = ServerConfigFile::loadFile(path);
    if (!loaded.isOk()) {
        return loaded.error;
    }
    if (auto error = validate(*loaded.settings)) {
        return error;
    }
    settings = std::move(*loaded.settings);
    return std::nullopt;
}

// Loads the state file named by the settings, or returns the error.
std::optional<std::string> loadStateDb(const ServerSettings& settings, std::optional<StateDb>& db) {
    StateLoadResult loaded = StateDb::loadFile(settings.getDbPath());
    if (!loaded.isOk()) {
        return loaded.error;
    }
    db = std::move(loaded.db);
    return std::nullopt;
}

const char* kUsage =
    "usage: interkom-server --config <file>\n"
    "       interkom-server --check-config <file>\n"
    "  --config  server.hcl; clients register over TCP on its controlPort\n"
    "  --check-config <file>  validate server.hcl and print a summary\n";

// Prints one stats line per client with a session.
void printStats(const ServerCore& core, const MixEngine& engine, const RtpDemuxReceiver& receiver) {
    for (const std::string& clientId : core.getSessionClientIds()) {
        std::cout << clientId << ": ";
        if (const auto jitterStats = engine.getJitterStats(clientId)) {
            std::cout << *jitterStats;
        }
        const auto listenerEndpoint = core.getListenerEndpoint(clientId);
        std::cout << " sent " << engine.getSentPacketCount(clientId) << " to "
                  << (listenerEndpoint ? RtpDemuxReceiver::formatEndpoint(*listenerEndpoint) : "none")
                  << " rejected-source " << engine.getRejectedPacketCount(clientId) << " unknown-ssrc "
                  << engine.getUnknownSsrcCount() << " dropped-sends " << receiver.getSendDroppedCount() << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    if (const auto checkPath = takeLeadingFlag(argc, argv, "--check-config")) {
        if (checkPath->error) {
            std::cerr << "usage: " << *checkPath->error << "\n";
            return EXIT_FAILURE;
        }
        ServerSettings settings;
        if (const auto error = loadServerSettings(checkPath->value, settings)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        std::optional<StateDb> stateDb;
        if (const auto error = loadStateDb(settings, stateDb)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        std::cout << describeServerSettings(settings) << describeStateDb(*stateDb);
        return EXIT_SUCCESS;
    }
    const auto configPath = takeLeadingFlag(argc, argv, "--config");
    if (!configPath || configPath->error) {
        std::cerr << kUsage;
        return EXIT_FAILURE;
    }
    ServerSettings settings;
    std::optional<StateDb> stateDb;
    if (const auto error = loadServerSettings(configPath->value, settings)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }
    if (const auto error = loadStateDb(settings, stateDb)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }

    if (argc > 1) {
        std::cerr << kUsage;
        return EXIT_FAILURE;
    }
    if (const auto error = stateDb->cleanUp(settings)) {
        std::cerr << "state: " << *error << "\n";
        return EXIT_FAILURE;
    }

    const int rtPriorityOffset = static_cast<int>(settings.server.rtPriorityOffset);
    // Receiver slots follow the mixer's structural input limit, so a reload never outgrows them.
    RtpDemuxReceiver receiver{2 * static_cast<std::size_t>(Mixer::kMaxInputs)};
    const RtpDemuxConfig receiverConfig{.rtPriorityOffset = rtPriorityOffset,
                                        .chunkPeriodNs = getChunkPeriodNs(settings.audio)};
    if (!receiver.start(settings.server.bindAddress, static_cast<std::uint16_t>(settings.server.rtpPort),
                        receiverConfig)) {
        std::cerr << "cannot bind " << settings.server.bindAddress << ":" << settings.server.rtpPort << "\n";
        return EXIT_FAILURE;
    }
    MixEngine engine{receiver, MixEngineConfig{.audio = settings.audio}};

    // Absolute deadlines: a late iteration is followed at once by the ones it
    // missed, so no tick is lost and later ticks do not shift.
    std::atomic<bool> isMixStopping{false};
    std::thread mixThread([&] {
        raiseThreadPriority(rtPriorityOffset, getChunkPeriodNs(settings.audio));
        const auto startTime = std::chrono::steady_clock::now();
        for (std::uint64_t tick = 0; !isMixStopping.load(std::memory_order_relaxed); ++tick) {
            std::this_thread::sleep_until(tickDeadline(startTime, tick + 1, settings.audio));
            engine.tick();
        }
    });
    const auto stopMixThread = [&] {
        isMixStopping.store(true, std::memory_order_relaxed);
        mixThread.join();
    };

    asio::io_context controlIo;
    control::ControlServer controlServer{
        controlIo, control::ControlServerConfig{.bindAddress = settings.server.bindAddress,
                                                .controlPort = static_cast<std::uint16_t>(settings.server.controlPort),
                                                .tickInterval = std::chrono::milliseconds(50)}};
    control::SessionRegistry registry{std::chrono::seconds(settings.server.sessionTimeoutS),
                                      [&settings](const std::string& clientId) { return settings.findClient(clientId) != nullptr; }};
    ServerCore core{settings, *stateDb, engine};
    control::ServerProtocol protocol{controlServer, registry, core, receiver.getLocalPort(),
                                     [] { return std::chrono::steady_clock::now(); }};
    ServerCommands commands{controlServer, registry, settings, *stateDb, core,
                            [] { return std::chrono::steady_clock::now(); }};
    const auto statsInterval = std::chrono::seconds(settings.server.statsIntervalS);
    auto nextStatsTime = std::chrono::steady_clock::now() + statsInterval;
    ConfigWatcher configWatcher{configPath->value};
    const auto writeLogLine = [](const std::string& line) { std::cout << line << std::endl; };
    ServerReloader reloader{settings, *stateDb, core, commands, registry, controlServer,
                            ServerReloaderOptions{.loadSettings = [&] { return ServerConfigFile::loadFile(configPath->value); },
                                                  .hasConfigChanged = [&] { return configWatcher.hasChanged(); },
                                                  .markConfigSeen = [&] { configWatcher.syncToFile(); },
                                                  .writeLog = writeLogLine}};
    ServerControlHandler handler{protocol, core, commands, [&] {
                                     engine.releaseRetired();
                                     if (std::chrono::steady_clock::now() < nextStatsTime) {
                                         return;
                                     }
                                     nextStatsTime += statsInterval;
                                     printStats(core, engine, receiver);
                                 }, &reloader};
    try {
        controlServer.start(handler);
    } catch (const asio::system_error& error) {
        std::cerr << "cannot listen on " << settings.server.bindAddress << ":" << settings.server.controlPort << ": "
                  << error.what() << "\n";
        stopMixThread();
        receiver.stop();
        return EXIT_FAILURE;
    }

    asio::signal_set stopSignals{controlIo, SIGINT, SIGTERM};
    stopSignals.async_wait([&](const asio::error_code& signalError, int) {
        if (!signalError) {
            controlServer.stop();
            controlIo.stop();
        }
    });

    std::cout << "server: control " << settings.server.bindAddress << ":" << controlServer.getLocalPort() << ", rtp "
              << receiver.getLocalPort() << " (ctrl-c to stop)" << std::endl;
    controlIo.run();

    stopMixThread();
    receiver.stop();
    return EXIT_SUCCESS;
}
