// ClientApp: state snapshot, events and local level saves, driven through the session callbacks.

#include "check.hpp"
#include "client/AudioDevice.hpp"
#include "client/ClientApp.hpp"
#include "config/ClientConfigFile.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace {

class FakeAudioDevice : public AudioDevice {
public:
    bool start(const AudioConfig&, CaptureCallback, PlaybackSource) override {
        ++startCount;
        if (isStartRefused) return false;
        isRunning = true;
        return true;
    }
    void stop() override { isRunning = false; }
    bool hasFailed() const override { return isFailed; }

    std::atomic<bool> isFailed{false};
    std::atomic<bool> isStartRefused{false};
    std::atomic<bool> isRunning{false};
    std::atomic<int> startCount{0};
};

// Records every event ClientApp sends.
struct RecordingEvents : ClientAppEvents {
    void onStateChanged(const ClientAppState& state) override {
        latestState = state;
        stateSnapshots.push_back(state);
        ++stateChangeCount;
    }
    void onLog(const std::string& line) override { logLines.push_back(line); }
    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override {
        alarms.push_back({fromClientId, durationSeconds});
    }
    void onError(const std::string& message) override { errorMessages.push_back(message); }

    ClientAppState latestState;
    std::vector<ClientAppState> stateSnapshots;
    int stateChangeCount = 0;
    std::vector<std::string> logLines;
    std::vector<ClientAlarm> alarms;
    std::vector<std::string> errorMessages;
};

std::string getTempPath(const std::string& name) {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "interkom_client_app_test";
    std::filesystem::create_directories(directory);
    return (directory / name).string();
}

ClientConfigFile loadConfig(const std::string& name) {
    const std::string path = getTempPath(name);
    std::ofstream{path, std::ios::trunc} << "client {\n  volume = 100\n  gain = 100\n}\n";
    ClientConfigFile::LoadResult result = ClientConfigFile::loadFile(path);
    CHECK(result.isOk());
    return std::move(*result.file);
}

ClientGroupState makeGroup(const std::string& id, bool isMuted) {
    ClientGroupState group;
    group.id = id;
    group.isMuted = isMuted;
    return group;
}

void groupStateUpdatesSnapshot() {
    ClientConfigFile configFile = loadConfig("groups.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onGroupStateChanged({makeGroup("g1", true), makeGroup("g2", false)});
    CHECK(app.getState().groups.size() == 2);
    CHECK(app.getState().groups[0].isMuted);
    CHECK(events.latestState.groups == app.getState().groups);
    CHECK(!events.logLines.empty() && events.logLines[0] == "[state] g1 mute on deaf off volume 100");
}

void configSetsNameGroupsAndClients() {
    ClientConfigFile configFile = loadConfig("config.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    ClientEffectiveConfig config;
    config.name = "beltpack";
    config.groups = {makeGroup("g1", false)};
    config.clients = {ClientPeer{.id = "c2", .name = "Two"}};
    app.onConfig(config);
    CHECK(events.latestState.name == "beltpack");
    CHECK(events.latestState.groups.size() == 1);
    CHECK(events.latestState.clients == config.clients);
    CHECK(events.logLines.back() == "[conf] name beltpack, 1 groups, 1 clients");
}

void connectionAndTalkStateAreTracked() {
    ClientConfigFile configFile = loadConfig("conn.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onConnectionState(ClientConnectionState::Registered);
    CHECK(events.latestState.connectionState == ClientConnectionState::Registered);
    CHECK(events.logLines.back() == "[conn] connected");
    SendToStatus status;
    status.target = SendToTarget{.groupId = "g1", .isExclusive = true};
    app.onSendToState(status);
    CHECK(events.latestState.sendTo.target == status.target);
    CHECK(events.logLines.back() == "[state] talk group g1 exclusive");
}

void alarmIsRecordedAndForwarded() {
    ClientConfigFile configFile = loadConfig("alarm.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onAlarm("c2", 5);
    CHECK(events.alarms.size() == 1 && events.alarms[0] == (ClientAlarm{"c2", 5}));
    CHECK(app.getState().lastAlarm == (ClientAlarm{"c2", 5}));
}

void localVolumeIsSavedToTheFile() {
    ClientConfigFile configFile = loadConfig("volume.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.setVolume(150);
    app.setGain(40);
    CHECK(events.latestState.volumePercent == 150 && events.latestState.gainPercent == 40);
    ClientConfigFile::LoadResult reloaded = ClientConfigFile::loadFile(getTempPath("volume.hcl"));
    CHECK(reloaded.isOk());
    CHECK(reloaded.file->getSettings().volume == 150 && reloaded.file->getSettings().gain == 40);
}

void serverVolumeIsNotSaved() {
    ClientConfigFile configFile = loadConfig("server_volume.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onVolume(70);
    CHECK(events.latestState.volumePercent == 70);
    CHECK(events.logLines.back() == "[state] volume 70");
}

void errorIsForwarded() {
    ClientConfigFile configFile = loadConfig("error.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onError("boom");
    CHECK(events.errorMessages == std::vector<std::string>{"boom"});
}

void rtpTargetStartsTheMedia() {
    ClientConfigFile configFile = loadConfig("media.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
    CHECK(events.latestState.isMediaRunning);
    CHECK(app.getJitterStats().has_value());
    app.stop();
    CHECK(!app.getState().isMediaRunning);
}

void commandsBeforeStartAreIgnored() {
    ClientConfigFile configFile = loadConfig("idle.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.setMute(std::nullopt, true);
    app.startSendTo({.clientId = "c2"});
    app.stopSendTo();
    app.sendAlarm("c2", 5);
    app.stop();
}

// Delays every snapshot, so a newer one could overtake it.
struct SlowEvents : RecordingEvents {
    void onStateChanged(const ClientAppState& state) override {
        if (isFirstCall.exchange(false)) std::this_thread::sleep_for(std::chrono::milliseconds{150});
        std::lock_guard lock{deliveryMutex};
        RecordingEvents::onStateChanged(state);
    }
    std::atomic<bool> isFirstCall{true};
    std::mutex deliveryMutex;
};

void snapshotsAreDeliveredInOrder() {
    ClientConfigFile configFile = loadConfig("order.hcl");
    FakeAudioDevice device;
    SlowEvents events;
    ClientApp app{configFile, device, events};
    std::thread volumeThread{[&] { app.setVolume(50); }};
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
    app.onGroupStateChanged({makeGroup("g1", true)});
    volumeThread.join();
    CHECK(events.latestState.volumePercent == 50);
    CHECK(events.latestState.groups.size() == 1);
}

void appRestartsAfterStop() {
    ClientConfigFile configFile = loadConfig("restart.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events};
    app.start();
    app.stop();
    CHECK(app.getState().connectionState == ClientConnectionState::Stopped);
    events.logLines.clear();
    events.stateSnapshots.clear();
    app.start();
    CHECK(!events.stateSnapshots.empty());
    CHECK(events.stateSnapshots.front().connectionState == ClientConnectionState::Connecting);
    app.setMute(std::nullopt, true);
    app.stop();
    CHECK(app.getState().connectionState == ClientConnectionState::Stopped);
    bool isConnecting = false;
    for (const std::string& line : events.logLines) isConnecting = isConnecting || line == "[conn] reconnecting";
    CHECK(isConnecting);
}

// Polls until the condition holds or two seconds pass.
template <typename Condition> bool waitFor(Condition condition) {
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (condition()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return condition();
}

// Waits for the real session's own state report, then fakes the registration.
void registerApp(ClientApp& app, const RecordingEvents& events) {
    CHECK(waitFor([&] { return std::find(events.logLines.begin(), events.logLines.end(), "[conn] reconnecting") != events.logLines.end(); }));
    app.onConnectionState(ClientConnectionState::Registered);
}

void audioFailureStopsMediaAndReportsOnce() {
    ClientConfigFile configFile = loadConfig("audio_fail.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events, ClientAppTiming{std::chrono::milliseconds{10}, std::chrono::milliseconds{50}}};
    app.start();
    app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
    CHECK(app.getState().isMediaRunning);
    device.isFailed = true;
    device.isStartRefused = true;
    CHECK(waitFor([&] { return app.getState().isAudioFailed; }));
    CHECK(!app.getState().isMediaRunning);
    CHECK(!device.isRunning);
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    app.stop();
    CHECK(std::count(events.errorMessages.begin(), events.errorMessages.end(), "audio device lost") == 1);
}

void audioRecoveryRestartsMedia() {
    ClientConfigFile configFile = loadConfig("audio_recover.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events, ClientAppTiming{std::chrono::milliseconds{10}, std::chrono::milliseconds{50}}};
    app.start();
    registerApp(app, events);
    app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
    device.isFailed = true;
    device.isStartRefused = true;
    CHECK(waitFor([&] { return app.getState().isAudioFailed; }));
    CHECK(waitFor([&] { return device.startCount >= 3; })); // retries while refused
    CHECK(app.getState().isAudioFailed);
    device.isFailed = false;
    device.isStartRefused = false;
    CHECK(waitFor([&] { return !app.getState().isAudioFailed; }));
    CHECK(app.getState().isMediaRunning);
    CHECK(device.isRunning);
    CHECK(std::find(events.logLines.begin(), events.logLines.end(), "[audio] device restored") != events.logLines.end());
    app.stop();
}

void failedFirstStartIsRetried() {
    ClientConfigFile configFile = loadConfig("audio_first_fail.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events, ClientAppTiming{std::chrono::milliseconds{10}, std::chrono::milliseconds{50}}};
    app.start();
    registerApp(app, events);
    device.isStartRefused = true;
    app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
    CHECK(app.getState().isAudioFailed);
    CHECK(!app.getState().isMediaRunning);
    device.isStartRefused = false;
    CHECK(waitFor([&] { return app.getState().isMediaRunning; }));
    CHECK(!app.getState().isAudioFailed);
    app.stop();
}

void noRetryWhileNotRegistered() {
    ClientConfigFile configFile = loadConfig("audio_unregistered.hcl");
    FakeAudioDevice device;
    RecordingEvents events;
    ClientApp app{configFile, device, events, ClientAppTiming{std::chrono::milliseconds{10}, std::chrono::milliseconds{50}}};
    app.start();
    registerApp(app, events);
    device.isStartRefused = true;
    app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
    app.onConnectionState(ClientConnectionState::Connecting);
    device.isStartRefused = false;
    std::this_thread::sleep_for(std::chrono::milliseconds{300});
    CHECK(!app.getState().isMediaRunning);
    CHECK(!device.isRunning);
    app.stop();
}

void stopLeavesNoMediaRunning() {
    for (int round = 0; round < 20; ++round) {
        ClientConfigFile configFile = loadConfig("audio_stop_race.hcl");
        FakeAudioDevice device;
        RecordingEvents events;
        ClientApp app{configFile, device, events, ClientAppTiming{std::chrono::milliseconds{1}, std::chrono::milliseconds{1}}};
        app.start();
        registerApp(app, events);
        app.onRtpTarget(RtpTarget{.serverIp = "127.0.0.1", .serverRtpPort = 40999, .ssrc = 7, .localIp = "127.0.0.1"});
        device.isFailed = true;
        device.isStartRefused = true;
        std::this_thread::sleep_for(std::chrono::milliseconds{3});
        device.isFailed = false;
        device.isStartRefused = false;
        app.stop();
        const int startsAtStop = device.startCount;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
        CHECK(device.startCount == startsAtStop);
        CHECK(!device.isRunning);
    }
}

} // namespace

int main() {
    audioFailureStopsMediaAndReportsOnce();
    audioRecoveryRestartsMedia();
    failedFirstStartIsRetried();
    noRetryWhileNotRegistered();
    stopLeavesNoMediaRunning();
    groupStateUpdatesSnapshot();
    configSetsNameGroupsAndClients();
    connectionAndTalkStateAreTracked();
    alarmIsRecordedAndForwarded();
    localVolumeIsSavedToTheFile();
    serverVolumeIsNotSaved();
    errorIsForwarded();
    rtpTargetStartsTheMedia();
    commandsBeforeStartAreIgnored();
    snapshotsAreDeliveredInOrder();
    appRestartsAfterStop();
    return 0;
}
