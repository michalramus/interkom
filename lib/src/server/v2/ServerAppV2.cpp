#include "server/v2/ServerAppV2.hpp"

#include "Clock.hpp"
#include "Mixer.hpp"
#include "ThreadPriority.hpp"

#include <iostream>
#include <sstream>
#include <utility>

namespace v2 {

namespace {

ServerAppV2Options fillDefaultOptions(ServerAppV2Options options) {
    if (!options.writeLog) {
        options.writeLog = [](const std::string& line) { std::cout << line << std::endl; };
    }
    return options;
}

control::UdpControlServerConfig makeControlConfig(const ServerSettings& settings, const ServerAppV2Options& options) {
    control::UdpControlServerConfig config;
    config.bindAddress = settings.server.bindAddress;
    config.controlPort = options.controlPort.value_or(static_cast<std::uint16_t>(settings.server.controlPort));
    config.tickInterval = options.tickInterval;
    return config;
}

} // namespace

ServerAppV2::ServerAppV2(asio::io_context& ioContext, ServerSettings& settings, KeyStateDb& keyStateDb, ServerAppV2Options options)
    : ioContext_(ioContext), settings_(settings), keyStateDb_(keyStateDb), options_(fillDefaultOptions(std::move(options))),
      // Receiver slots follow the mixer's input limit, so a reload never outgrows them.
      receiver_(2 * static_cast<std::size_t>(Mixer::kMaxInputs)), engine_(receiver_, MixEngineConfig{.audio = settings.audio}),
      controlServer_(ioContext, makeControlConfig(settings, options_)), configWatcher_(options_.configPath, options_.configPollInterval) {}

ServerAppV2::~ServerAppV2() { stop(); }

std::optional<std::string> ServerAppV2::start() {
    const std::uint16_t rtpPort = options_.rtpPort.value_or(static_cast<std::uint16_t>(settings_.server.rtpPort));
    const RtpReceiveConfig receiveConfig{.rtPriorityOffset = static_cast<int>(settings_.server.rtPriorityOffset),
                                         .chunkPeriodNs = getChunkPeriodNs(settings_.audio)};
    if (!receiver_.start(settings_.server.bindAddress, rtpPort, receiveConfig)) {
        return "cannot bind rtp " + settings_.server.bindAddress + ":" + std::to_string(rtpPort);
    }
    ServerCommandsV2Options commandsOptions;
    commandsOptions.writeLog = options_.writeLog;
    commandsOptions.getLastRtpTime = [this](const std::string& clientId) { return engine_.getLastRtpTime(clientId); };
    commandsOptions.serverRtpPort = receiver_.getLocalPort();
    commandsOptions.onlineWindow = options_.onlineWindow;
    commandsOptions.post = [this](std::function<void()> task) { asio::post(ioContext_, std::move(task)); };
    commandsOptions.configPath = options_.configPath;
    commandsOptions.markConfigSeen = [this] { configWatcher_.syncToFile(); };
    commands_.emplace(settings_, keyStateDb_, controlServer_, std::move(commandsOptions));
    core_.emplace(settings_, engine_, ServerCoreV2Options{.writeLog = options_.writeLog});
    commands_->setRoutingChangedCallback([this] { applyRouting(); });
    try {
        controlServer_.start(*this);
    } catch (const asio::system_error& error) {
        receiver_.stop();
        return "cannot listen on " + settings_.server.bindAddress + ":" + std::to_string(makeControlConfig(settings_, options_).controlPort) +
               ": " + error.what();
    }
    startMixThread();
    nextStatsTime_ = std::chrono::steady_clock::now() + std::chrono::seconds(settings_.server.statsIntervalS);
    isStarted_ = true;
    return std::nullopt;
}

void ServerAppV2::stop() {
    if (!isStarted_) return;
    isStarted_ = false;
    controlServer_.stop();
    stopMixThread();
    receiver_.stop();
}

std::uint16_t ServerAppV2::getControlPort() const { return controlServer_.getLocalPort(); }

std::optional<protocol::Frame> ServerAppV2::onRequest(const control::PeerRef& peer, const protocol::Frame& request) {
    return commands_->onRequest(peer, request);
}

std::optional<control::PeerRef> ServerAppV2::getSessionPeer(const control::SessionKey& session) const {
    return commands_->getSessionPeer(session);
}

void ServerAppV2::onFrameIdsWrapped() { commands_->onFrameIdsWrapped(); }

void ServerAppV2::onTick() {
    // A failed reload is logged by reloadSettings.
    if (configWatcher_.hasChanged()) commands_->reloadSettings();
    commands_->onTick();
    core_->onTick();
    engine_.releaseRetired();
    writeStats();
}

void ServerAppV2::applyRouting() {
    core_->applySessions(commands_->getSessionTable().getSessions(), commands_->buildRouting().getRouting());
}

void ServerAppV2::startMixThread() {
    isMixStopping_.store(false);
    const AudioConfig audio = settings_.audio;
    const bool isRealtime = options_.isRealtime;
    const int rtPriorityOffset = static_cast<int>(settings_.server.rtPriorityOffset);
    // Absolute deadlines: a late iteration is followed at once by the ones it missed.
    mixThread_ = std::thread([this, audio, isRealtime, rtPriorityOffset] {
        if (isRealtime) raiseThreadPriority(rtPriorityOffset, getChunkPeriodNs(audio));
        const auto startTime = std::chrono::steady_clock::now();
        for (std::uint64_t tick = 0; !isMixStopping_.load(std::memory_order_relaxed); ++tick) {
            std::this_thread::sleep_until(tickDeadline(startTime, tick + 1, audio));
            engine_.tick();
        }
    });
}

void ServerAppV2::stopMixThread() {
    isMixStopping_.store(true, std::memory_order_relaxed);
    if (mixThread_.joinable()) mixThread_.join();
}

void ServerAppV2::writeStats() {
    if (settings_.server.statsIntervalS == 0 || std::chrono::steady_clock::now() < nextStatsTime_) return;
    nextStatsTime_ = std::chrono::steady_clock::now() + std::chrono::seconds(settings_.server.statsIntervalS);
    for (const std::string& clientId : core_->getSessionClientIds()) {
        std::ostringstream statsLine;
        const SessionV2* session = commands_->getSessionTable().findSessionByClientId(clientId);
        statsLine << (session != nullptr ? session->name : clientId) << ": ";
        if (const std::optional<JitterBuffer::Stats> jitterStats = engine_.getJitterStats(clientId)) statsLine << *jitterStats;
        const std::optional<UdpEndpoint> listenerEndpoint = core_->getListenerEndpoint(clientId);
        statsLine << " sent " << engine_.getSentPacketCount(clientId) << " to "
                  << (listenerEndpoint ? formatEndpoint(*listenerEndpoint) : "none") << " rejected-source "
                  << engine_.getRejectedPacketCount(clientId) << " unknown-ssrc " << engine_.getUnknownSsrcCount() << " dropped-sends "
                  << receiver_.getSendDroppedCount();
        options_.writeLog(statsLine.str());
    }
}

} // namespace v2
