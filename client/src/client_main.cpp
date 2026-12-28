// Beltpack: mic to the server, the server's mix to the speaker.
//
//   Mic --push--> RTPSender ------------------------------> server
//   server --> RTPReceiver --add--> JitterBuffer --pull--> Speaker
//
// The speaker's device callback is the clock: each chunk it needs pulls one
// chunk out of the jitter buffer, so playout runs on the device's own clock. Addresses come
// from the command line, everything else is ClientConfig (Config.hpp), built at startup.
//
//   interkom-client-cli [--config <file>] --server-rtp-port <port> [--ssrc <n>] <server-ip>
//   interkom-client-cli --check-config <file>
//
// --config loads client.hcl (README, HCL config): the device settings, and the client id is
// generated into the file if missing. --check-config validates, prints a summary and exits; it never writes.

#include "audio/Audio.hpp"
#include "cli.hpp"
#include "config/ClientConfigFile.hpp"
#include "Config.hpp"
#include "jitter/JitterBuffer.hpp"
#include "rtp/RTPReceiver.hpp"
#include "rtp/RTPSender.hpp"
#include "rtp/RtpDemuxReceiver.hpp"

#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace {

// Loads and validates client.hcl, then writes the client id if missing and asked to; or returns the error.
std::optional<std::string> loadClientSettings(const std::string& path, bool isWritingId, ClientSettings& settings) {
    ClientConfigFile::LoadResult loaded = ClientConfigFile::loadFile(path);
    if (!loaded.isOk()) {
        return loaded.error;
    }
    if (auto error = validate(loaded.file->getSettings())) {
        return error;
    }
    if (isWritingId) {
        if (auto error = loaded.file->ensureClientId()) {
            return error;
        }
    }
    settings = loaded.file->getSettings();
    return std::nullopt;
}

// The arguments after --config.
struct ClientArgs {
    std::optional<std::uint16_t> serverRtpPort;
    std::optional<std::uint32_t> ssrc;
    std::string serverAddress;
};

// False if an option is unknown or malformed, or the server address is missing or given twice.
bool parseArgs(int argc, char** argv, ClientArgs& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "--server-rtp-port" && i + 1 < argc) {
            args.serverRtpPort = parse_port(argv[++i]);
            if (!args.serverRtpPort) {
                return false;
            }
        } else if (argument == "--ssrc" && i + 1 < argc) {
            std::uint32_t ssrc = 0;
            const std::string_view text = argv[++i];
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), ssrc);
            if (text.empty() || error != std::errc{} || end != text.data() + text.size() || ssrc == 0) {
                return false;
            }
            args.ssrc = ssrc;
        } else if (!argument.starts_with("--") && args.serverAddress.empty()) {
            args.serverAddress = argv[i];
        } else {
            return false;
        }
    }
    return args.serverRtpPort && !args.serverAddress.empty();
}

// A port the OS has free right now, 0 if none could be bound.
std::uint16_t findFreeUdpPort(const std::string& address) {
    RtpDemuxReceiver probe{1};
    if (!probe.start(address, 0)) {
        return 0;
    }
    const std::uint16_t port = probe.getLocalPort();
    probe.stop();
    return port;
}

} // namespace

int main(int argc, char** argv) {
    ClientConfig config;
    std::uint16_t configuredRtpPort = 0;
    if (const auto checkPath = takeLeadingFlag(argc, argv, "--check-config")) {
        if (checkPath->error) {
            std::cerr << "usage: " << *checkPath->error << "\n";
            return EXIT_FAILURE;
        }
        ClientSettings settings;
        if (const auto error = loadClientSettings(checkPath->value, false, settings)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        std::cout << "id " << (settings.id.empty() ? "(not set)" : settings.id) << "\nserver " << settings.serverHost << ":" << settings.serverPort
                  << "\nlink " << settings.link << "\nvolume " << settings.volume << "\ngain " << settings.gain
                  << "\n";
        return EXIT_SUCCESS;
    }
    if (const auto configPath = takeLeadingFlag(argc, argv, "--config")) {
        if (configPath->error) {
            std::cerr << "usage: " << *configPath->error << "\n";
            return EXIT_FAILURE;
        }
        ClientSettings settings;
        if (const auto error = loadClientSettings(configPath->value, true, settings)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        config.device = settings.device;
        configuredRtpPort = static_cast<std::uint16_t>(settings.rtpPort);
    }
    if (const auto error = validate(config)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }

    ClientArgs args;
    if (!parseArgs(argc, argv, args)) {
        std::cerr << "usage: " << argv[0] << " [--config <file>] --server-rtp-port <port> [--ssrc <n>] <server-ip>\n"
                  << "       " << argv[0] << " --check-config <file>\n"
                  << "  --config           client.hcl\n"
                  << "  --check-config <file>  validate client.hcl and print a summary\n"
                  << "  --server-rtp-port  server's RTP port (server.rtpPort); our mic is sent there\n"
                  << "  --ssrc             SSRC of our mic stream, as given to the server (random if omitted)\n"
                  << "  server-ip          server address\n"
                  << "The port the server sends our mix to is client.rtpPort in client.hcl (0 picks a free one).\n";
        return EXIT_FAILURE;
    }
    const std::string& serverAddress = args.serverAddress;
    std::random_device randomDevice;
    std::uint32_t ssrc = args.ssrc ? *args.ssrc : randomDevice();
    while (ssrc == 0) {
        ssrc = randomDevice();
    }
    std::uint16_t receivePort = configuredRtpPort;
    if (receivePort == 0) {
        receivePort = findFreeUdpPort(config.bindAddress);
        if (receivePort == 0) {
            std::cerr << "no free UDP port\n";
            return EXIT_FAILURE;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    JitterBuffer jitter{config.audio, config.jitter};
    RTPReceiver receiver{{.address = config.bindAddress, .port = receivePort}, config.audio.sampleRate,
                         [&](std::uint32_t timestamp, const std::int16_t* samples,
                             std::uint16_t frames, bool isTalkspurtStart) {
                             jitter.add(timestamp, samples, frames, isTalkspurtStart);
                         }};

    RTPSender sender{{.address = serverAddress, .port = *args.serverRtpPort, .ssrc = ssrc}, config.audio,
                    config.rtPriorityOffset};
    Mic mic{config.audio, config.device, [&](const std::int32_t* samples, std::uint32_t frames) { sender.push(samples, frames); }};

    // Speaker callback thread only.
    std::uint64_t tick = 0;
    Speaker speaker{config.audio, config.device, [&] { return jitter.pull(tick++); }};

    if (!receiver.start() || !sender.start() || !speaker.start() || !mic.start()) {
        return EXIT_FAILURE;
    }

    std::cout << "client: sending to " << serverAddress << ":" << *args.serverRtpPort << " with ssrc " << ssrc
              << ", receiving on " << receivePort << " (ctrl-c to stop)\n";
    while (!g_quit.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(config.statsInterval);
        std::cout << jitter.getStats() << "\n";
    }

    // Stop the producers before what they feed.
    mic.stop();
    speaker.stop();
    sender.stop();
    receiver.stop();
    return EXIT_SUCCESS;
}
