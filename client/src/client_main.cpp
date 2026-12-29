// Beltpack CLI: speaks the session protocol and runs the audio path.
//
//   interkom-client-cli --config <file>
//   interkom-client-cli --check-config <file>
//
// Threads: an asio thread runs ClientSession and its events, ClientMedia has its own media
// threads, a stdin thread cuts the input into lines, the main thread runs them (CliCommands.hpp). --config loads
// client.hcl and generates the client id into the file if missing; --check-config validates,
// prints a summary and exits; it never writes.

#include "audio/SystemAudioDevice.hpp"
#include "cli.hpp"
#include "client/ClientMedia.hpp"
#include "client/ClientSession.hpp"
#include "client/CliCommands.hpp"
#include "config/ClientConfigFile.hpp"

#include "client/MediaMuteRule.hpp"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <asio.hpp>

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

const char* getConnectionName(ClientConnectionState state) {
    switch (state) {
    case ClientConnectionState::Connecting: return "reconnecting";
    case ClientConnectionState::Registering: return "registering";
    case ClientConnectionState::Registered: return "connected";
    case ClientConnectionState::VersionRejected: return "version rejected, retrying";
    case ClientConnectionState::Stopped: return "stopped";
    }
    return "unknown";
}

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

// Session events and the media they drive; commands from stdin come in on the main thread.
class ClientApp : public ClientSessionEvents {
public:
    ClientApp(const ClientSettings& settings, ClientConfigFile& configFile)
        : settings_(settings), configFile_(configFile), device_(settings.device), volumePercent_(settings.volume),
          gainPercent_(settings.gain) {}

    void setSession(ClientSession* session) { session_ = session; }

    void onConnectionState(ClientConnectionState state) override {
        {
            std::lock_guard lock{mutex_};
            if (state == ClientConnectionState::Registered && connectionState_ != ClientConnectionState::Registered) {
                isRtpTargetPending_ = true;
            }
            connectionState_ = state;
        }
        printLine(std::string{"[conn] "} + getConnectionName(state));
        stateChanged_.notify_all();
    }

    void onConfig(const ClientEffectiveConfig& config) override {
        std::vector<std::string> lines;
        {
            std::lock_guard lock{mutex_};
            const bool isAudioChanged = config_.audio.sampleRate != config.audio.sampleRate ||
                                        config_.audio.framesPerChunk != config.audio.framesPerChunk;
            const bool isChanged = isAudioChanged || !(config_.jitter == config.jitter);
            config_ = config;
            groups_ = config.groups;
            lines.push_back("[conf] name " + config.name + ", " + std::to_string(config.groups.size()) + " groups, " +
                            std::to_string(config.clients.size()) + " clients");
            // After a REGISTER the media is restarted with this config by onRtpTarget.
            if (isChanged && !isRtpTargetPending_ && media_ != nullptr && media_->isRunning() &&
                !media_->reconfigure(config.audio, config.jitter)) {
                lines.push_back("[error] media restart failed");
            }
            applyMuteToMedia();
        }
        printLines(lines);
    }

    void onGroupStateChanged(const std::vector<ClientGroupState>& groups) override {
        std::vector<std::string> lines;
        {
            std::lock_guard lock{mutex_};
            groups_ = groups;
            for (const ClientGroupState& group : groups) {
                lines.push_back("[state] " + group.id + " mute " + (group.isMuted ? "on" : "off") + " deaf " +
                                (group.isDeaf ? "on" : "off") + " volume " + std::to_string(group.volume));
            }
            applyMuteToMedia();
        }
        printLines(lines);
    }

    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override {
        printLine("[alarm] from " + fromClientId + " " + std::to_string(durationSeconds) + "s");
        std::lock_guard lock{mutex_};
        if (media_ != nullptr) media_->playAlarm(std::chrono::seconds{durationSeconds});
    }

    void onVolume(std::uint32_t volumePercent) override {
        printLine("[state] volume " + std::to_string(volumePercent));
        std::lock_guard lock{mutex_};
        volumePercent_ = volumePercent;
        if (media_ != nullptr) media_->setVolume(volumePercent);
    }

    void onGain(std::uint32_t gainPercent) override {
        printLine("[state] gain " + std::to_string(gainPercent));
        std::lock_guard lock{mutex_};
        gainPercent_ = gainPercent;
        if (media_ != nullptr) media_->setGain(gainPercent);
    }

    void onSendToState(const SendToStatus& status) override {
        {
            std::lock_guard lock{mutex_};
            sendStatus_ = status;
            applyMuteToMedia();
        }
        printLine("[state] talk " + describeSendTo(status));
    }

    void onRtpTarget(const RtpTarget& target) override {
        std::string line;
        {
            std::lock_guard lock{mutex_};
            isRtpTargetPending_ = false;
            if (media_ != nullptr) media_->stop();
            ClientMediaConfig mediaConfig;
            mediaConfig.audio = config_.audio;
            mediaConfig.jitter = config_.jitter;
            media_ = std::make_unique<ClientMedia>(device_, mediaConfig);
            const ClientMediaEndpoints endpoints{.localAddress = target.localIp,
                                                 .localPort = static_cast<std::uint16_t>(settings_.rtpPort),
                                                 .serverAddress = target.serverIp,
                                                 .serverRtpPort = target.serverRtpPort,
                                                 .ssrc = target.ssrc};
            if (!media_->start(endpoints)) {
                media_.reset();
                line = "[error] cannot start audio (device or socket); control keeps running";
            } else {
                media_->setVolume(volumePercent_);
                media_->setGain(gainPercent_);
                applyMuteToMedia();
                line = "[media] rtp " + target.localIp + ":" + std::to_string(media_->getLocalPort()) + " -> " +
                       target.serverIp + ":" + std::to_string(target.serverRtpPort) + " ssrc " +
                       std::to_string(target.ssrc);
            }
        }
        printLine(line);
    }

    void onError(const std::string& message) override { printLine("[error] " + message); }

    // Runs one parsed command; false once the user wants to leave.
    bool runCommand(const CliCommand& command) {
        switch (command.type) {
        case CliCommandType::Empty: break;
        case CliCommandType::Mute: session_->setMute(command.groupId, true); break;
        case CliCommandType::Unmute: session_->setMute(command.groupId, false); break;
        case CliCommandType::Deaf: session_->setDeaf(command.groupId, true); break;
        case CliCommandType::Undeaf: session_->setDeaf(command.groupId, false); break;
        case CliCommandType::TalkClient:
            session_->startSendTo({.clientId = command.targetId, .isExclusive = command.isExclusive});
            break;
        case CliCommandType::TalkGroup:
            session_->startSendTo({.groupId = command.targetId, .isExclusive = command.isExclusive});
            break;
        case CliCommandType::Stop: session_->stopSendTo(); break;
        case CliCommandType::Alarm: session_->sendAlarm(command.targetId, command.number); break;
        case CliCommandType::Volume: setLocalLevel(true, command.number); break;
        case CliCommandType::Gain: setLocalLevel(false, command.number); break;
        case CliCommandType::Status: printStatus(); break;
        case CliCommandType::Help: printLine(getCliHelpText()); break;
        case CliCommandType::Quit: return false;
        }
        return true;
    }

    // Waits until the session reports Stopped, or the time is up.
    void waitUntilStopped(std::chrono::milliseconds timeout) {
        std::unique_lock lock{mutex_};
        stateChanged_.wait_for(lock, timeout, [&] { return connectionState_ == ClientConnectionState::Stopped; });
    }

    void stopMedia() {
        std::lock_guard lock{mutex_};
        if (media_ != nullptr) media_->stop();
    }

    void printLine(const std::string& line) {
        std::lock_guard lock{printMutex_};
        std::cout << line << std::endl;
    }

private:
    static std::string describeSendTo(const SendToStatus& status) {
        if (!status.target) return status.isPending ? "stopping" : "off";
        std::string text = status.target->clientId ? "client " + *status.target->clientId : "group " + *status.target->groupId;
        if (status.target->isExclusive) text += " exclusive";
        if (status.errorCode) text += " refused " + std::to_string(*status.errorCode);
        else if (status.isPending) text += " pending";
        return text;
    }

    // Mutes the media by the group mutes and SEND-TO (MediaMuteRule.hpp).
    // Gotcha: call it only with mutex_ locked; it reads groups_ and sendStatus_.
    void applyMuteToMedia() {
        if (media_ != nullptr) media_->setMuted(isMediaMuted(groups_, sendStatus_));
    }

    void printLines(const std::vector<std::string>& lines) {
        for (const std::string& line : lines) printLine(line);
    }

    void setLocalLevel(bool isVolume, std::uint32_t percent) {
        std::optional<std::string> saveError;
        {
            std::lock_guard lock{mutex_};
            if (isVolume) {
                volumePercent_ = percent;
                if (media_ != nullptr) media_->setVolume(percent);
            } else {
                gainPercent_ = percent;
                if (media_ != nullptr) media_->setGain(percent);
            }
        }
        saveError = isVolume ? configFile_.saveVolume(percent) : configFile_.saveGain(percent);
        if (saveError) printLine("[error] saving: " + *saveError);
        printLine(std::string{"[state] "} + (isVolume ? "volume " : "gain ") + std::to_string(percent));
    }

    void printStatus() {
        std::string text;
        {
            std::lock_guard lock{mutex_};
            text += std::string{"connection "} + getConnectionName(connectionState_) + "\n";
            text += "volume " + std::to_string(volumePercent_) + " gain " + std::to_string(gainPercent_) + "\n";
            for (const ClientGroupState& group : groups_) {
                text += "group " + group.id + " mute " + (group.isMuted ? "on" : "off") + " deaf " +
                        (group.isDeaf ? "on" : "off") + " volume " + std::to_string(group.volume) + "\n";
            }
            text += "talk " + describeSendTo(sendStatus_) + "\n";
            if (media_ != nullptr && media_->isRunning()) {
                std::ostringstream jitterText;
                jitterText << media_->getJitterStats();
                text += "jitter " + jitterText.str() + "\n";
            } else {
                text += "media not running\n";
            }
        }
        text.pop_back();
        printLine(text);
    }

    ClientSettings settings_;
    ClientConfigFile& configFile_;
    ClientSession* session_ = nullptr;
    SystemAudioDevice device_;

    std::mutex mutex_; // guards everything below
    std::condition_variable stateChanged_;
    std::unique_ptr<ClientMedia> media_;
    ClientEffectiveConfig config_;
    std::vector<ClientGroupState> groups_;
    SendToStatus sendStatus_;
    ClientConnectionState connectionState_ = ClientConnectionState::Connecting;
    std::uint32_t volumePercent_;
    std::uint32_t gainPercent_;
    bool isRtpTargetPending_ = false; // registered, onRtpTarget will restart the media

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
        const ClientSettings& settings = file->getSettings();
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

    ClientApp app{settings, *configFile};
    ClientSessionConfig sessionConfig;
    sessionConfig.clientId = settings.id;
    sessionConfig.link = settings.link;
    sessionConfig.serverHost = settings.serverHost;
    sessionConfig.serverPort = static_cast<std::uint16_t>(settings.serverPort);
    if (settings.fixedRtpPort) sessionConfig.fixedRtpPort = static_cast<std::uint16_t>(settings.rtpPort);

    asio::io_context ioContext;
    auto workGuard = asio::make_work_guard(ioContext);
    {
        ClientSession session{ioContext, sessionConfig, app, &*configFile};
        app.setSession(&session);
        std::thread ioThread{[&] { ioContext.run(); }};
        session.start();
        app.printLine("client " + settings.id + " -> " + settings.serverHost + ":" + std::to_string(settings.serverPort) +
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
                    app.printLine("[error] " + parsed.error + "\n" + getCliHelpText());
                } else {
                    isRunning = app.runCommand(*parsed.command);
                }
            }
        }

        session.stop();
        app.waitUntilStopped(std::chrono::seconds{3});
        app.stopMedia();
        workGuard.reset();
        ioContext.stop();
        ioThread.join();
    }
    return EXIT_SUCCESS;
}
