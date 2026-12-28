// Mixer: every client hears everyone but themselves.
//
//   client i --> RTPReceiver --add--> JitterBuffer i --+
//                                                      +--> Mixer (all)
//   Subtractor i = Mixer - JitterBuffer i --push--> RTPSender --> client i
//
// There is no audio device, so the mixing thread paces itself on absolute
// steady_clock deadlines and pulls every client's mix-minus once per tick.
// Clients come from the command line, everything else is ServerConfig (Config.hpp), built at startup.
//
//   interkom-server [--config <file>] <ip:recv:send>...
//   interkom-server --check-config <file>
//
// --config loads server.hcl (README, HCL config); until the session protocol exists
// every command-line client uses its "ethernet" jitter profile.
// --check-config validates the file, prints a summary and exits.
//
// recv is the server port receiving that client's audio, send is the client's
// port the server sends its mix to.

#include "Clock.hpp"
#include "Config.hpp"
#include "cli.hpp"
#include "config/ServerConfigFile.hpp"
#include "jitter/JitterBuffer.hpp"
#include "Mixer.hpp"
#include "Subtractor.hpp"
#include "state/StateDb.hpp"
#include "rtp/RTPReceiver.hpp"
#include "rtp/RTPSender.hpp"
#include "ThreadPriority.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

struct Peer {
    std::string address;       // where the client listens
    std::uint16_t receivePort; // server receives this client on it
    std::uint16_t clientPort;  // server sends this client's mix to it
};

// ip:recv:send. Split on the last two colons, so the address keeps any of its own.
std::optional<Peer> parse_client(std::string_view text) {
    const std::string_view::size_type second = text.rfind(':');
    if (second == std::string_view::npos || second == 0) {
        return std::nullopt;
    }
    const std::string_view::size_type first = text.rfind(':', second - 1);
    if (first == std::string_view::npos || first == 0) {
        return std::nullopt;
    }
    const auto receivePort = parse_port(text.substr(first + 1, second - first - 1));
    const auto clientPort = parse_port(text.substr(second + 1));
    if (!receivePort || !clientPort) {
        return std::nullopt;
    }
    return Peer{std::string(text.substr(0, first)), *receivePort, *clientPort};
}

struct Client {
    Client(const Peer& peer, const ServerConfig& config, Mixer& mixer)
        : jitter(config.audio, config.jitter),
          receiver({.address = config.bindAddress, .port = peer.receivePort}, config.audio.sampleRate,
                   [this](std::uint32_t timestamp, const std::int16_t* samples,
                          std::uint16_t frames, bool isTalkspurtStart) {
                       jitter.add(timestamp, samples, frames, isTalkspurtStart);
                   }),
          sender({.address = peer.address, .port = peer.clientPort}, config.audio,
                 config.rtPriorityOffset),
          minus(&mixer, &jitter) {}

    JitterBuffer jitter;
    RTPReceiver receiver;
    RTPSender sender;
    Subtractor minus;
};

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

ServerConfig makeServerConfig(const ServerSettings& settings) {
    ServerConfig config;
    config.audio = settings.audio;
    config.jitter = settings.getJitterProfile("ethernet");
    config.bindAddress = settings.server.bindAddress;
    config.statsInterval = std::chrono::seconds(settings.server.statsIntervalS);
    config.rtPriorityOffset = static_cast<int>(settings.server.rtPriorityOffset);
    return config;
}

} // namespace

int main(int argc, char** argv) {
    ServerConfig config;
    ServerSettings runSettings;
    std::optional<StateDb> runStateDb;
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
    if (const auto configPath = takeLeadingFlag(argc, argv, "--config")) {
        if (configPath->error) {
            std::cerr << "usage: " << *configPath->error << "\n";
            return EXIT_FAILURE;
        }
        if (const auto error = loadServerSettings(configPath->value, runSettings)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        if (const auto error = loadStateDb(runSettings, runStateDb)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        config = makeServerConfig(runSettings);
    }
    if (const auto error = validate(config)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }

    std::vector<Peer> peers;
    const int count = argc - 1;
    bool valid = count >= 1 && count <= Mixer::kMaxInputs;
    for (int i = 1; valid && i < argc; ++i) {
        const auto peer = parse_client(argv[i]);
        valid = peer.has_value();
        if (valid) {
            peers.push_back(*peer);
        }
    }
    if (!valid) {
        std::cerr << "usage: " << argv[0] << " [--config <file>] <ip:recv:send>...  (1 to " << unsigned{Mixer::kMaxInputs}
                  << " clients)\n"
                  << "  --config  server.hcl\n"
                  << "  --check-config <file>  validate server.hcl and print a summary\n"
                  << "  ip    client address\n"
                  << "  recv  server port receiving this client's audio\n"
                  << "  send  client port the mix is sent to\n";
        return EXIT_FAILURE;
    }

    if (runStateDb) {
        if (const auto error = runStateDb->cleanUp(runSettings)) {
            std::cerr << "state: " << *error << "\n";
            return EXIT_FAILURE;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    Mixer mixer{config.audio.framesPerChunk};
    std::vector<std::unique_ptr<Client>> clients;
    std::vector<Mixer::Entry> layout;
    for (const Peer& peer : peers) {
        clients.push_back(std::make_unique<Client>(peer, config, mixer));
        layout.push_back({.input = &clients.back()->jitter, .weight = Mixer::kUnityWeight});
    }
    if (!mixer.publish(layout)) {
        std::cerr << "failed to publish the mixer layout\n";
        return EXIT_FAILURE;
    }

    for (auto& client : clients) {
        if (!client->receiver.start() || !client->sender.start()) {
            return EXIT_FAILURE;
        }
    }
    // Absolute deadlines: a late iteration is followed at once by the ones it
    // missed, so no tick is lost and later ticks do not shift.
    std::thread mixing([&] {
        raiseThreadPriority(config.rtPriorityOffset, getChunkPeriodNs(config.audio));
        const auto start = std::chrono::steady_clock::now();
        for (std::uint64_t tick = 0; !g_quit.load(std::memory_order_relaxed); ++tick) {
            std::this_thread::sleep_until(tickDeadline(start, tick + 1, config.audio));
            for (auto& client : clients) {
                client->sender.push(client->minus.pull(tick), config.audio.framesPerChunk);
            }
        }
    });

    std::cout << "server: " << peers.size() << " clients (ctrl-c to stop)\n";
    while (!g_quit.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(config.statsInterval);
        for (std::uint8_t i = 0; i < clients.size(); ++i) { // <= kMaxInputs
            std::cout << "client " << unsigned{i} << ": " << clients[i]->jitter.getStats() << "\n";
        }
    }

    mixing.join();
    for (auto& client : clients) {
        client->receiver.stop();
        client->sender.stop();
    }
    return EXIT_SUCCESS;
}
