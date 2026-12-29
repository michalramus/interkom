#pragma once

#include "client/ClientEffectiveConfig.hpp"
#include "client/ClientSession.hpp"
#include "jitter/JitterBuffer.hpp"

#include <asio.hpp>
#include <asio/steady_timer.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class AudioDevice;
class ClientConfigFile;
class ClientMedia;
struct ClientSettings;

// The last ALARM the server sent to this client.
struct ClientAlarm {
    std::string fromClientId;
    std::uint32_t durationSeconds = 0;

    bool operator==(const ClientAlarm& other) const = default;
};

// Everything a front-end shows about the client.
struct ClientAppState {
    ClientConnectionState connectionState = ClientConnectionState::Connecting;
    std::string name;
    std::vector<ClientGroupState> groups; // display order
    std::vector<ClientPeer> clients;
    SendToStatus sendTo;
    std::uint32_t volumePercent = 100;
    std::uint32_t gainPercent = 100;
    bool isMediaRunning = false;
    std::optional<ClientAlarm> lastAlarm;
    bool isAudioFailed = false; // the audio device was lost; media restarts when it is back
};

// What a front-end hears from ClientApp; called on the asio thread or the caller's thread.
class ClientAppEvents {
public:
    virtual ~ClientAppEvents() = default;
    // Must not block or wait on another thread (called under a lock).
    virtual void onStateChanged(const ClientAppState&) {}
    // A human-readable activity line, like "[conn] connected".
    virtual void onLog(const std::string& /*line*/) {}
    virtual void onAlarm(const std::string& /*fromClientId*/, std::uint32_t /*durationSeconds*/) {}
    virtual void onError(const std::string& /*message*/) {}
};

// How often ClientApp checks the audio device and retries after it was lost.
struct ClientAppTiming {
    std::chrono::milliseconds devicePollInterval{500};
    std::chrono::milliseconds deviceRetryInterval{2000};
};

// Returns the CLI word for a connection state, like "connected".
const char* getConnectionName(ClientConnectionState state);

// Returns the talk state as text, like "group g1 exclusive pending".
std::string describeSendTo(const SendToStatus& status);

// The client behind any front-end: runs the session on its own asio thread and drives the media from it.
// Commands may be called from any thread; the session callbacks are public only so tests can drive them.
class ClientApp : public ClientSessionEvents {
public:
    ClientApp(ClientConfigFile& configFile, AudioDevice& device, ClientAppEvents& events,
              ClientAppTiming timing = {});
    ~ClientApp() override;

    ClientApp(const ClientApp&) = delete;
    ClientApp& operator=(const ClientApp&) = delete;

    // Starts the asio thread and connects; reconnects until stop(). Can be called again after stop().
    void start();
    // Stops the session, waits up to the timeout for it, then stops the media and the asio thread.
    void stop(std::chrono::milliseconds timeout = std::chrono::seconds{3});

    void setMute(std::optional<std::string> groupId, bool isMuted);
    void setDeaf(std::optional<std::string> groupId, bool isDeaf);
    void startSendTo(SendToTarget target);
    void stopSendTo();
    void sendAlarm(std::string targetClientId, std::uint32_t durationSeconds);
    // Applies the local speaker volume and saves it to client.hcl.
    void setVolume(std::uint32_t volumePercent);
    // Applies the local mic gain and saves it to client.hcl.
    void setGain(std::uint32_t gainPercent);

    ClientAppState getState() const;
    // Jitter buffer stats while the media runs.
    std::optional<JitterBuffer::Stats> getJitterStats() const;

    void onConnectionState(ClientConnectionState state) override;
    void onConfig(const ClientEffectiveConfig& config) override;
    void onGroupStateChanged(const std::vector<ClientGroupState>& groups) override;
    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override;
    void onVolume(std::uint32_t volumePercent) override;
    void onGain(std::uint32_t gainPercent) override;
    void onSendToState(const SendToStatus& status) override;
    void onRtpTarget(const RtpTarget& target) override;
    void onError(const std::string& message) override;

private:
    void applyMuteToMedia();
    bool startMedia(const RtpTarget& target, std::string& logLine);
    void scheduleDevicePoll();
    void pollDevice();
    void setLocalLevel(bool isVolume, std::uint32_t percent);
    void notifyStateChanged();
    void logLines(const std::vector<std::string>& lines);

    ClientConfigFile& configFile_;
    AudioDevice& device_;
    ClientAppEvents& events_;
    ClientAppTiming timing_;
    std::uint32_t localRtpPort_ = 0;

    asio::io_context ioContext_;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> workGuard_;
    std::unique_ptr<ClientSession> session_;
    asio::steady_timer devicePollTimer_{ioContext_};
    std::thread ioThread_;

    std::recursive_mutex notifyMutex_; // keeps snapshots delivered in the order they were taken
    mutable std::mutex mutex_; // guards everything below
    std::condition_variable stateChanged_;
    std::unique_ptr<ClientMedia> media_;
    ClientEffectiveConfig config_;
    ClientAppState state_;
    std::optional<RtpTarget> latestRtpTarget_;
    std::chrono::steady_clock::time_point nextRetryTime_;
    bool isStopping_ = false;
    bool isRtpTargetPending_ = false; // registered, onRtpTarget will restart the media
};
