// Server: every client's mic to one UDP port, a mix back to each client.
//
//   client --RTP--> RtpDemuxReceiver (one port, told apart by SSRC) --> JitterBuffer --+
//                                                                                      +--> MixEngine
//   client <--RTP-- RtpDemuxReceiver::sendTo <-- per-listener mix, limiter  <----------+
//
// There is no audio device, so the mix thread paces itself on absolute steady_clock
// deadlines and calls MixEngine::tick() once per chunk. The main thread releases retired
// objects and prints one stats line per client. Everything else comes from server.hcl and state.hcl.
//
//   interkom-server --config <file> <id>=<ip>:<port>:<ssrc>...
//   interkom-server --check-config <file>
//
// Until the session protocol exists the clients come from the command line: each must be in
// server.hcl, sends audio with the given SSRC, and gets its mix at ip:port.

#include "Clock.hpp"
#include "cli.hpp"
#include "config/ServerConfigFile.hpp"
#include "jitter/JitterBuffer.hpp"
#include "state/StateDb.hpp"
#include "mix/MixEngine.hpp"
#include "mix/RoutingInput.hpp"
#include "rtp/RtpDemuxReceiver.hpp"
#include "ThreadPriority.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

// A random nonzero SSRC that is not in usedSsrcs; it is added there.
std::uint32_t makeServerSsrc(std::mt19937& generator, std::set<std::uint32_t>& usedSsrcs) {
    std::uint32_t ssrc = 0;
    do {
        ssrc = generator();
    } while (ssrc == 0 || !usedSsrcs.insert(ssrc).second);
    return ssrc;
}

const char* kUsage =
    "usage: interkom-server --config <file> <id>=<ip>:<port>:<ssrc>...\n"
    "       interkom-server --check-config <file>\n"
    "  --config  server.hcl; every client id must be in it\n"
    "  --check-config <file>  validate server.hcl and print a summary\n"
    "  id    client id from server.hcl\n"
    "  ip    client address the mix is sent to\n"
    "  port  client UDP port the mix is sent to\n"
    "  ssrc  SSRC the client sends its mic with\n";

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

    std::vector<ClientSpec> clientSpecs;
    for (int i = 1; i < argc; ++i) {
        const ClientSpecResult parsed = parseClientSpec(argv[i]);
        if (!parsed.spec) {
            std::cerr << *parsed.error << "\n" << kUsage;
            return EXIT_FAILURE;
        }
        clientSpecs.push_back(*parsed.spec);
    }
    if (const auto error = validateClientSpecs(settings, clientSpecs)) {
        std::cerr << *error << "\n" << kUsage;
        return EXIT_FAILURE;
    }
    if (const auto error = stateDb->cleanUp(settings)) {
        std::cerr << "state: " << *error << "\n";
        return EXIT_FAILURE;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    const int rtPriorityOffset = static_cast<int>(settings.server.rtPriorityOffset);
    RtpDemuxReceiver receiver{clientSpecs.size()};
    const RtpDemuxConfig receiverConfig{.rtPriorityOffset = rtPriorityOffset,
                                        .chunkPeriodNs = getChunkPeriodNs(settings.audio)};
    if (!receiver.start(settings.server.bindAddress, static_cast<std::uint16_t>(settings.server.rtpPort),
                        receiverConfig)) {
        std::cerr << "cannot bind " << settings.server.bindAddress << ":" << settings.server.rtpPort << "\n";
        return EXIT_FAILURE;
    }

    MixEngine engine{receiver, MixEngineConfig{.audio = settings.audio}};
    std::mt19937 ssrcGenerator{std::random_device{}()};
    std::set<std::uint32_t> usedSsrcs;
    std::vector<std::string> clientIds;
    for (const ClientSpec& spec : clientSpecs) {
        usedSsrcs.insert(spec.ssrc);
    }
    for (const ClientSpec& spec : clientSpecs) {
        const auto endpoint = RtpDemuxReceiver::resolveEndpoint(spec.address, spec.port);
        if (!endpoint) {
            std::cerr << "bad address " << spec.address << ":" << spec.port << "\n";
            return EXIT_FAILURE;
        }
        const JitterConfig jitterConfig = resolveClientConfig(settings, spec.clientId, "ethernet").jitter;
        const bool isAdded =
            engine.addSource(spec.clientId, spec.ssrc, jitterConfig, resolveClientDsp(settings, spec.clientId)) &&
            engine.addListener(spec.clientId, *endpoint, makeServerSsrc(ssrcGenerator, usedSsrcs),
                               settings.dsp.output);
        if (!isAdded) {
            std::cerr << "cannot add client " << spec.clientId << "\n";
            return EXIT_FAILURE;
        }
        clientIds.push_back(spec.clientId);
    }
    if (!engine.applyRouting(buildRouting(settings, *stateDb, clientIds))) {
        std::cerr << "cannot apply routing\n";
        return EXIT_FAILURE;
    }

    // Absolute deadlines: a late iteration is followed at once by the ones it
    // missed, so no tick is lost and later ticks do not shift.
    std::thread mixThread([&] {
        raiseThreadPriority(rtPriorityOffset, getChunkPeriodNs(settings.audio));
        const auto startTime = std::chrono::steady_clock::now();
        for (std::uint64_t tick = 0; !g_quit.load(std::memory_order_relaxed); ++tick) {
            std::this_thread::sleep_until(tickDeadline(startTime, tick + 1, settings.audio));
            engine.tick();
        }
    });

    std::cout << "server: " << clientSpecs.size() << " clients on " << settings.server.bindAddress << ":"
              << receiver.getLocalPort() << " (ctrl-c to stop)\n";
    const auto statsInterval = std::chrono::seconds(settings.server.statsIntervalS);
    auto nextStatsTime = std::chrono::steady_clock::now() + statsInterval;
    while (!g_quit.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        engine.releaseRetired();
        if (std::chrono::steady_clock::now() < nextStatsTime) {
            continue;
        }
        nextStatsTime += statsInterval;
        for (const ClientSpec& spec : clientSpecs) {
            std::cout << spec.clientId << ": ";
            if (const auto jitterStats = engine.getJitterStats(spec.clientId)) {
                std::cout << *jitterStats;
            }
            std::cout << " sent " << engine.getSentPacketCount(spec.clientId) << " unknown-ssrc "
                      << engine.getUnknownSsrcCount() << " dropped-sends " << receiver.getSendDroppedCount() << "\n";
        }
    }

    mixThread.join();
    receiver.stop();
    return EXIT_SUCCESS;
}
