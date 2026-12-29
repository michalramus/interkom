#include "client/ClientApp.hpp"

#include "client/ClientMedia.hpp"
#include "client/MediaMuteRule.hpp"
#include "config/ClientConfigFile.hpp"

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

std::string describeSendTo(const SendToStatus& status) {
    if (!status.target) return status.isPending ? "stopping" : "off";
    std::string text = status.target->clientId ? "client " + *status.target->clientId : "group " + *status.target->groupId;
    if (status.target->isExclusive) text += " exclusive";
    if (status.errorCode) text += " refused " + std::to_string(*status.errorCode);
    else if (status.isPending) text += " pending";
    return text;
}

ClientApp::ClientApp(ClientConfigFile& configFile, AudioDevice& device, ClientAppEvents& events,
                     ClientAppTiming timing)
    : configFile_(configFile), device_(device), events_(events), timing_(timing) {
    const ClientSettings settings = configFile.getSettings();
    localRtpPort_ = settings.rtpPort;
    state_.volumePercent = settings.volume;
    state_.gainPercent = settings.gain;
}

ClientApp::~ClientApp() { stop(); }

void ClientApp::start() {
    if (session_ != nullptr) return;
    const ClientSettings settings = configFile_.getSettings();
    ClientSessionConfig sessionConfig;
    sessionConfig.clientId = settings.id;
    sessionConfig.link = settings.link;
    sessionConfig.serverHost = settings.serverHost;
    sessionConfig.serverPort = static_cast<std::uint16_t>(settings.serverPort);
    if (settings.fixedRtpPort) sessionConfig.fixedRtpPort = static_cast<std::uint16_t>(settings.rtpPort);
    {
        std::lock_guard lock{mutex_};
        state_.connectionState = ClientConnectionState::Connecting;
        isStopping_ = false;
    }
    ioContext_.restart();
    workGuard_.emplace(asio::make_work_guard(ioContext_));
    session_ = std::make_unique<ClientSession>(ioContext_, sessionConfig, *this, &configFile_);
    ioThread_ = std::thread{[this] { ioContext_.run(); }};
    notifyStateChanged();
    session_->start();
    scheduleDevicePoll();
}

void ClientApp::stop(std::chrono::milliseconds timeout) {
    {
        std::lock_guard lock{mutex_};
        isStopping_ = true;
    }
    if (session_ != nullptr) {
        devicePollTimer_.cancel();
        session_->stop();
        std::unique_lock lock{mutex_};
        stateChanged_.wait_for(lock, timeout,
                               [&] { return state_.connectionState == ClientConnectionState::Stopped; });
    }
    bool isMediaStopped = false;
    {
        std::lock_guard lock{mutex_};
        if (media_ != nullptr) {
            media_->stop();
            media_.reset();
            state_.isMediaRunning = false;
            isMediaStopped = true;
        }
    }
    if (session_ != nullptr) {
        workGuard_.reset();
        ioContext_.stop();
        ioThread_.join();
        devicePollTimer_.cancel();
        session_.reset();
    }
    if (isMediaStopped) notifyStateChanged();
}

void ClientApp::setMute(std::optional<std::string> groupId, bool isMuted) {
    if (session_ != nullptr) session_->setMute(std::move(groupId), isMuted);
}

void ClientApp::setDeaf(std::optional<std::string> groupId, bool isDeaf) {
    if (session_ != nullptr) session_->setDeaf(std::move(groupId), isDeaf);
}

void ClientApp::startSendTo(SendToTarget target) {
    if (session_ != nullptr) session_->startSendTo(std::move(target));
}

void ClientApp::stopSendTo() {
    if (session_ != nullptr) session_->stopSendTo();
}

void ClientApp::sendAlarm(std::string targetClientId, std::uint32_t durationSeconds) {
    if (session_ != nullptr) session_->sendAlarm(std::move(targetClientId), durationSeconds);
}

void ClientApp::setVolume(std::uint32_t volumePercent) { setLocalLevel(true, volumePercent); }

void ClientApp::setGain(std::uint32_t gainPercent) { setLocalLevel(false, gainPercent); }

ClientAppState ClientApp::getState() const {
    std::lock_guard lock{mutex_};
    return state_;
}

std::optional<JitterBuffer::Stats> ClientApp::getJitterStats() const {
    std::lock_guard lock{mutex_};
    if (media_ == nullptr || !media_->isRunning()) return std::nullopt;
    return media_->getJitterStats();
}

void ClientApp::onConnectionState(ClientConnectionState state) {
    {
        std::lock_guard lock{mutex_};
        if (state == ClientConnectionState::Registered && state_.connectionState != ClientConnectionState::Registered) {
            isRtpTargetPending_ = true;
        }
        if (state != ClientConnectionState::Registered) latestRtpTarget_.reset();
        state_.connectionState = state;
    }
    stateChanged_.notify_all();
    events_.onLog(std::string{"[conn] "} + getConnectionName(state));
    notifyStateChanged();
}

void ClientApp::onConfig(const ClientEffectiveConfig& config) {
    std::vector<std::string> lines;
    std::optional<std::string> errorMessage;
    {
        std::lock_guard lock{mutex_};
        const bool isAudioChanged = config_.audio.sampleRate != config.audio.sampleRate ||
                                    config_.audio.framesPerChunk != config.audio.framesPerChunk;
        const bool isChanged = isAudioChanged || !(config_.jitter == config.jitter);
        config_ = config;
        state_.name = config.name;
        state_.groups = config.groups;
        state_.clients = config.clients;
        lines.push_back("[conf] name " + config.name + ", " + std::to_string(config.groups.size()) + " groups, " +
                        std::to_string(config.clients.size()) + " clients");
        // After a REGISTER the media is restarted with this config by onRtpTarget.
        if (isChanged && !isRtpTargetPending_ && media_ != nullptr && media_->isRunning() &&
            !media_->reconfigure(config.audio, config.jitter)) {
            errorMessage = "media restart failed";
        }
        applyMuteToMedia();
    }
    logLines(lines);
    if (errorMessage) events_.onError(*errorMessage);
    notifyStateChanged();
}

void ClientApp::onGroupStateChanged(const std::vector<ClientGroupState>& groups) {
    std::vector<std::string> lines;
    {
        std::lock_guard lock{mutex_};
        state_.groups = groups;
        for (const ClientGroupState& group : groups) {
            lines.push_back("[state] " + group.id + " mute " + (group.isMuted ? "on" : "off") + " deaf " +
                            (group.isDeaf ? "on" : "off") + " volume " + std::to_string(group.volume));
        }
        applyMuteToMedia();
    }
    logLines(lines);
    notifyStateChanged();
}

void ClientApp::onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) {
    events_.onAlarm(fromClientId, durationSeconds);
    {
        std::lock_guard lock{mutex_};
        state_.lastAlarm = ClientAlarm{fromClientId, durationSeconds};
        if (media_ != nullptr) media_->playAlarm(std::chrono::seconds{durationSeconds});
    }
    notifyStateChanged();
}

void ClientApp::onVolume(std::uint32_t volumePercent) {
    events_.onLog("[state] volume " + std::to_string(volumePercent));
    {
        std::lock_guard lock{mutex_};
        state_.volumePercent = volumePercent;
        if (media_ != nullptr) media_->setVolume(volumePercent);
    }
    notifyStateChanged();
}

void ClientApp::onGain(std::uint32_t gainPercent) {
    events_.onLog("[state] gain " + std::to_string(gainPercent));
    {
        std::lock_guard lock{mutex_};
        state_.gainPercent = gainPercent;
        if (media_ != nullptr) media_->setGain(gainPercent);
    }
    notifyStateChanged();
}

void ClientApp::onSendToState(const SendToStatus& status) {
    {
        std::lock_guard lock{mutex_};
        state_.sendTo = status;
        applyMuteToMedia();
    }
    events_.onLog("[state] talk " + describeSendTo(status));
    notifyStateChanged();
}

void ClientApp::onRtpTarget(const RtpTarget& target) {
    std::string line;
    bool isStarted = false;
    bool isRestored = false;
    {
        std::lock_guard lock{mutex_};
        if (isStopping_) return;
        isRtpTargetPending_ = false;
        latestRtpTarget_ = target;
        isStarted = startMedia(target, line);
        // A fresh target while the device was lost counts as the retry.
        isRestored = isStarted && state_.isAudioFailed;
        state_.isAudioFailed = !isStarted;
        if (!isStarted) nextRetryTime_ = std::chrono::steady_clock::now() + timing_.deviceRetryInterval;
        state_.isMediaRunning = isStarted;
    }
    if (isStarted) events_.onLog(line);
    else events_.onError("cannot start audio (device or socket); control keeps running");
    if (isRestored) events_.onLog("[audio] device restored");
    notifyStateChanged();
}

// Replaces the media with a new one aimed at target; false if it did not start.
// Gotcha: call it only with mutex_ locked.
bool ClientApp::startMedia(const RtpTarget& target, std::string& logLine) {
    if (isStopping_) return false;
    if (media_ != nullptr) media_->stop();
    ClientMediaConfig mediaConfig;
    mediaConfig.audio = config_.audio;
    mediaConfig.jitter = config_.jitter;
    media_ = std::make_unique<ClientMedia>(device_, mediaConfig);
    const ClientMediaEndpoints endpoints{.localAddress = target.localIp,
                                         .localPort = static_cast<std::uint16_t>(localRtpPort_),
                                         .serverAddress = target.serverIp,
                                         .serverRtpPort = target.serverRtpPort,
                                         .ssrc = target.ssrc};
    media_->setVolume(state_.volumePercent);
    media_->setGain(state_.gainPercent);
    applyMuteToMedia();
    if (!media_->start(endpoints)) {
        media_.reset();
        return false;
    }
    logLine = "[media] rtp " + target.localIp + ":" + std::to_string(media_->getLocalPort()) + " -> " +
              target.serverIp + ":" + std::to_string(target.serverRtpPort) + " ssrc " +
              std::to_string(target.ssrc);
    return true;
}

void ClientApp::scheduleDevicePoll() {
    devicePollTimer_.expires_after(timing_.devicePollInterval);
    devicePollTimer_.async_wait([this](const std::error_code& error) {
        if (error) return;
        pollDevice();
        scheduleDevicePoll();
    });
}

// Stops the media when the device died, then retries starting it until the device is back.
void ClientApp::pollDevice() {
    bool isLost = false;
    bool isRestored = false;
    std::string line;
    {
        std::lock_guard lock{mutex_};
        if (isStopping_) return;
        const auto nowTime = std::chrono::steady_clock::now();
        if (!state_.isAudioFailed) {
            if (media_ == nullptr || !media_->isRunning() || !device_.hasFailed()) return;
            media_->stop();
            media_.reset();
            state_.isMediaRunning = false;
            state_.isAudioFailed = true;
            nextRetryTime_ = nowTime + timing_.deviceRetryInterval;
            isLost = true;
        } else if (state_.connectionState == ClientConnectionState::Registered && latestRtpTarget_ &&
                   !isRtpTargetPending_ && nowTime >= nextRetryTime_) {
            nextRetryTime_ = nowTime + timing_.deviceRetryInterval;
            if (startMedia(*latestRtpTarget_, line)) {
                state_.isMediaRunning = true;
                state_.isAudioFailed = false;
                isRestored = true;
            }
        } else {
            return;
        }
    }
    if (isLost) events_.onError("audio device lost");
    if (isRestored) {
        events_.onLog(line);
        events_.onLog("[audio] device restored");
    }
    notifyStateChanged();
}

void ClientApp::onError(const std::string& message) { events_.onError(message); }

// Mutes the media by the group mutes and SEND-TO (MediaMuteRule.hpp).
// Gotcha: call it only with mutex_ locked; it reads state_.
void ClientApp::applyMuteToMedia() {
    if (media_ != nullptr) media_->setMuted(isMediaMuted(state_.groups, state_.sendTo));
}

void ClientApp::setLocalLevel(bool isVolume, std::uint32_t percent) {
    {
        std::lock_guard lock{mutex_};
        if (isVolume) {
            state_.volumePercent = percent;
            if (media_ != nullptr) media_->setVolume(percent);
        } else {
            state_.gainPercent = percent;
            if (media_ != nullptr) media_->setGain(percent);
        }
    }
    const std::optional<std::string> saveError = isVolume ? configFile_.saveVolume(percent) : configFile_.saveGain(percent);
    if (saveError) events_.onError("saving: " + *saveError);
    events_.onLog(std::string{"[state] "} + (isVolume ? "volume " : "gain ") + std::to_string(percent));
    notifyStateChanged();
}

void ClientApp::notifyStateChanged() {
    std::lock_guard lock{notifyMutex_};
    events_.onStateChanged(getState());
}

void ClientApp::logLines(const std::vector<std::string>& lines) {
    for (const std::string& line : lines) events_.onLog(line);
}
