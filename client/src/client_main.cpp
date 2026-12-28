// Beltpack: mic to the server, the server's mix to the speaker.
//
//   Mic --push--> RTPSender ------------------------------> server
//   server --> RTPReceiver --add--> JitterBuffer --pull--> Speaker
//
// The speaker's device callback is the clock: each chunk it needs pulls one
// chunk out of the jitter buffer, so playout runs on the device's own clock. Addresses come
// from the command line, everything else is ClientConfig (Config.hpp), built at startup.
//
//   interkom-client-cli [--config <file>] <server-ip> <receive-port> <send-port>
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

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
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

} // namespace

int main(int argc, char** argv) {
    ClientConfig config;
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
    }
    if (const auto error = validate(config)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }

    const auto receivePort = argc == 4 ? parse_port(argv[2]) : std::nullopt;
    const auto sendPort = argc == 4 ? parse_port(argv[3]) : std::nullopt;
    if (!receivePort || !sendPort) {
        std::cerr << "usage: " << argv[0] << " [--config <file>] <server-ip> <receive-port> <send-port>\n"
                  << "  --config      client.hcl\n"
                  << "  --check-config <file>  validate client.hcl and print a summary\n"
                  << "  receive-port  local port the server sends our mix to\n"
                  << "  send-port     server port our mic is sent to\n";
        return EXIT_FAILURE;
    }
    const std::string serverAddress = argv[1];

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    JitterBuffer jitter{config.audio, config.jitter};
    RTPReceiver receiver{{.address = config.bindAddress, .port = *receivePort}, config.audio.sampleRate,
                         [&](std::uint32_t timestamp, const std::int16_t* samples,
                             std::uint16_t frames, bool isTalkspurtStart) {
                             jitter.add(timestamp, samples, frames, isTalkspurtStart);
                         }};

    RTPSender sender{{.address = serverAddress, .port = *sendPort}, config.audio,
                    config.rtPriorityOffset};
    Mic mic{config.audio, config.device, [&](const std::int32_t* samples, std::uint32_t frames) { sender.push(samples, frames); }};

    // Speaker callback thread only.
    std::uint64_t tick = 0;
    Speaker speaker{config.audio, config.device, [&] { return jitter.pull(tick++); }};

    if (!receiver.start() || !sender.start() || !speaker.start() || !mic.start()) {
        return EXIT_FAILURE;
    }

    std::cout << "client: sending to " << serverAddress << ":" << *sendPort << ", receiving on "
              << *receivePort << " (ctrl-c to stop)\n";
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
