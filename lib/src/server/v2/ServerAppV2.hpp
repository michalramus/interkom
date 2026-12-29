#pragma once

#include "config/ConfigWatcher.hpp"
#include "config/ServerConfigV2.hpp"
#include "control/UdpControlServer.hpp"
#include "mix/MixEngine.hpp"
#include "rtp/RtpDemuxReceiver.hpp"
#include "server/v2/ServerCommandsV2.hpp"
#include "server/v2/ServerCoreV2.hpp"
#include "state/KeyStateDb.hpp"

#include <asio.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <thread>

namespace v2 {

// How ServerAppV2 runs; unset ports come from the settings.
struct ServerAppV2Options {
    std::string configPath; // server.hcl, watched for changes
    std::optional<std::uint16_t> controlPort; // 0 picks a free port
    std::optional<std::uint16_t> rtpPort;     // 0 picks a free port
    std::chrono::milliseconds tickInterval{50};
    std::chrono::milliseconds configPollInterval{1000};
    std::chrono::milliseconds onlineWindow{5000}; // a client without any datagram for this long is offline
    bool isRealtime = true; // raises the mix thread's priority
    std::function<void(const std::string& line)> writeLog;
};

// The whole v2 server: UDP and WebSocket control, sessions, the mix graph and the mix thread.
// Control thread only: everything runs on the io_context's thread except the mix and RTP receive threads.
class ServerAppV2 : private control::PeerHandler {
public:
    ServerAppV2(asio::io_context& ioContext, ServerSettings& settings, KeyStateDb& keyStateDb, ServerAppV2Options options = {});
    ~ServerAppV2() override;
    ServerAppV2(const ServerAppV2&) = delete;
    ServerAppV2& operator=(const ServerAppV2&) = delete;

    // Binds RTP and control and starts the mix thread; the error if a bind failed.
    std::optional<std::string> start();
    // Stops control first, then the mix thread, then RTP.
    void stop();
    std::uint16_t getControlPort() const;
    std::uint16_t getRtpPort() const { return receiver_.getLocalPort(); }
    ServerCommandsV2& getCommands() { return *commands_; }

private:
    std::optional<protocol::Frame> onRequest(const control::PeerRef& peer, const protocol::Frame& request) override;
    std::optional<control::PeerRef> getSessionPeer(const control::SessionKey& session) const override;
    void onFrameIdsWrapped() override;
    void onTick() override;

    void applyRouting();
    void startMixThread();
    void stopMixThread();
    // Writes one stats line per session once the stats interval passed.
    void writeStats();

    asio::io_context& ioContext_;
    ServerSettings& settings_;
    KeyStateDb& keyStateDb_;
    ServerAppV2Options options_;
    RtpDemuxReceiver receiver_;
    MixEngine engine_;
    control::UdpControlServer controlServer_;
    ConfigWatcher configWatcher_;
    std::optional<ServerCommandsV2> commands_;
    std::optional<ServerCoreV2> core_;
    std::atomic<bool> isMixStopping_{false};
    std::thread mixThread_;
    std::chrono::steady_clock::time_point nextStatsTime_;
    bool isStarted_ = false;
};

} // namespace v2
