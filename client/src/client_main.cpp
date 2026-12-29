// Beltpack CLI: speaks the session protocol and runs the audio path.
//
//   interkom-client-cli --config <file>
//   interkom-client-cli --check-config <file>
//
// Threads: ClientApp runs the session on its asio thread, ClientMedia has its own media
// threads, a stdin thread cuts the input into lines, the main thread runs them (CliCommands.hpp). --config loads
// client.hcl and generates the client id into the file if missing; --check-config validates,
// prints a summary and exits; it never writes.

#include "audio/SystemAudioDevice.hpp"
#include "cli.hpp"
#include "client/ClientApp.hpp"
#include "client/CliCommands.hpp"
#include "config/ClientConfigFile.hpp"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
// Loads and validates client.hcl, then writes the client id if missing and asked to; or returns the error.
std::optional<std::string> loadClientFile(const std::string& path, bool isWritingId, std::optional<ClientConfigFile>& file) {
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
    file = std::move(loaded.file);
    return std::nullopt;
}

// Prints ClientApp's events and runs the stdin commands on it.
class CliFrontEnd : public ClientAppEvents {
public:
    void setApp(ClientApp* app) { app_ = app; }

    void onLog(const std::string& line) override { printLine(line); }

    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override {
        printLine("[alarm] from " + fromClientId + " " + std::to_string(durationSeconds) + "s");
    }

    void onError(const std::string& message) override { printLine("[error] " + message); }

    // Runs one parsed command; false once the user wants to leave.
    bool runCommand(const CliCommand& command) {
        switch (command.type) {
        case CliCommandType::Empty: break;
        case CliCommandType::Mute: app_->setMute(command.groupId, true); break;
        case CliCommandType::Unmute: app_->setMute(command.groupId, false); break;
        case CliCommandType::Deaf: app_->setDeaf(command.groupId, true); break;
        case CliCommandType::Undeaf: app_->setDeaf(command.groupId, false); break;
        case CliCommandType::TalkClient:
            app_->startSendTo({.clientId = command.targetId, .isExclusive = command.isExclusive});
            break;
        case CliCommandType::TalkGroup:
            app_->startSendTo({.groupId = command.targetId, .isExclusive = command.isExclusive});
            break;
        case CliCommandType::Stop: app_->stopSendTo(); break;
        case CliCommandType::Alarm: app_->sendAlarm(command.targetId, command.number); break;
        case CliCommandType::Volume: app_->setVolume(command.number); break;
        case CliCommandType::Gain: app_->setGain(command.number); break;
        case CliCommandType::Status: printStatus(); break;
        case CliCommandType::Help: printLine(getCliHelpText()); break;
        case CliCommandType::Quit: return false;
        }
        return true;
    }

    void printLine(const std::string& line) {
        std::lock_guard lock{printMutex_};
        std::cout << line << std::endl;
    }

private:
    void printStatus() {
        const ClientAppState state = app_->getState();
        std::string text;
        text += std::string{"connection "} + getConnectionName(state.connectionState) + "\n";
        text += "volume " + std::to_string(state.volumePercent) + " gain " + std::to_string(state.gainPercent) + "\n";
        for (const ClientGroupState& group : state.groups) {
            text += "group " + group.id + " mute " + (group.isMuted ? "on" : "off") + " deaf " +
                    (group.isDeaf ? "on" : "off") + " volume " + std::to_string(group.volume) + "\n";
        }
        text += "talk " + describeSendTo(state.sendTo) + "\n";
        if (const auto jitterStats = app_->getJitterStats()) {
            std::ostringstream jitterText;
            jitterText << *jitterStats;
            text += "jitter " + jitterText.str() + "\n";
        } else {
            text += "media not running\n";
        }
        text.pop_back();
        printLine(text);
    }

    ClientApp* app_ = nullptr;
    std::mutex printMutex_;
};

// Reads stdin on its own thread and hands out the complete lines.
class StdinLineReader {
public:
    StdinLineReader() : shared_(std::make_shared<Shared>()) {
        // Detached: a read on stdin cannot be interrupted, so the thread ends with the process.
        std::thread{[shared = shared_] { readLines(*shared); }}.detach();
    }

    enum class Result { Line, Timeout, EndOfInput };

    // Waits up to the timeout for the next line.
    Result getNextLine(std::string& line, std::chrono::milliseconds timeout) {
        std::unique_lock lock{shared_->mutex};
        shared_->changed.wait_for(lock, timeout, [&] { return !shared_->lines.empty() || shared_->isEnded; });
        if (!shared_->lines.empty()) {
            line = std::move(shared_->lines.front());
            shared_->lines.pop_front();
            return Result::Line;
        }
        return shared_->isEnded ? Result::EndOfInput : Result::Timeout;
    }

private:
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<std::string> lines;
        bool isEnded = false;
    };

    static void pushLine(Shared& shared, std::string line) {
        {
            std::lock_guard lock{shared.mutex};
            shared.lines.push_back(std::move(line));
        }
        shared.changed.notify_all();
    }

    static void readLines(Shared& shared) {
        std::string pendingText;
        char buffer[4096];
        while (true) {
#ifdef _WIN32
            const int count = ::_read(0, buffer, sizeof(buffer));
#else
            const ssize_t count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
#endif
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            pendingText.append(buffer, static_cast<std::size_t>(count));
            std::size_t lineEnd;
            while ((lineEnd = pendingText.find('\n')) != std::string::npos) {
                pushLine(shared, pendingText.substr(0, lineEnd));
                pendingText.erase(0, lineEnd + 1);
            }
        }
        if (!pendingText.empty()) pushLine(shared, std::move(pendingText));
        {
            std::lock_guard lock{shared.mutex};
            shared.isEnded = true;
        }
        shared.changed.notify_all();
    }

    std::shared_ptr<Shared> shared_;
};

} // namespace

int main(int argc, char** argv) {
    if (const auto checkPath = takeLeadingFlag(argc, argv, "--check-config")) {
        if (checkPath->error) {
            std::cerr << "usage: " << *checkPath->error << "\n";
            return EXIT_FAILURE;
        }
        std::optional<ClientConfigFile> file;
        if (const auto error = loadClientFile(checkPath->value, false, file)) {
            std::cerr << "config: " << *error << "\n";
            return EXIT_FAILURE;
        }
        const ClientSettings settings = file->getSettings();
        std::cout << "id " << (settings.id.empty() ? "(not set)" : settings.id) << "\nserver " << settings.serverHost << ":" << settings.serverPort
                  << "\nlink " << settings.link << "\nvolume " << settings.volume << "\ngain " << settings.gain
                  << "\n";
        return EXIT_SUCCESS;
    }
    const auto configPath = takeLeadingFlag(argc, argv, "--config");
    if (!configPath || configPath->error || argc != 1) {
        std::cerr << "usage: " << argv[0] << " --config <file>\n"
                  << "       " << argv[0] << " --check-config <file>\n"
                  << "  --config <file>        run with this client.hcl (the client id is written into it if missing)\n"
                  << "  --check-config <file>  validate client.hcl and print a summary\n"
                  << "Commands are read from stdin; type help for the list.\n";
        return EXIT_FAILURE;
    }
    std::optional<ClientConfigFile> configFile;
    if (const auto error = loadClientFile(configPath->value, true, configFile)) {
        std::cerr << "config: " << *error << "\n";
        return EXIT_FAILURE;
    }
    const ClientSettings settings = configFile->getSettings();

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    SystemAudioDevice device{settings.device};
    CliFrontEnd frontEnd;
    ClientApp app{*configFile, device, frontEnd};
    frontEnd.setApp(&app);
    app.start();
    frontEnd.printLine("client " + settings.id + " -> " + settings.serverHost + ":" + std::to_string(settings.serverPort) +
                       " (type help for commands)");

    StdinLineReader inputReader;
    bool isRunning = true;
    std::string line;
    while (isRunning && !g_quit.load(std::memory_order_relaxed)) {
        const auto result = inputReader.getNextLine(line, std::chrono::milliseconds{100});
        if (result == StdinLineReader::Result::EndOfInput) {
            // No more commands; keep running until a signal.
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
        } else if (result == StdinLineReader::Result::Line) {
            const CliParseResult parsed = parseCliCommand(line);
            if (!parsed.command) {
                frontEnd.printLine("[error] " + parsed.error + "\n" + getCliHelpText());
            } else {
                isRunning = frontEnd.runCommand(*parsed.command);
            }
        }
    }
    app.stop();
    return EXIT_SUCCESS;
}
