// The whole v2 server on loopback: UDP REGISTER, RTP in, each client's mix out, LEAVE, direct talk dim, out of range.

#include "check.hpp"
#include "rtp/RtpPacket.hpp"
#include "rtp/UdpSocket.hpp"
#include "server/v2/ServerAppV2.hpp"

#include <asio.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace {

const std::string kAnnaId = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBenId = "22222222-2222-4222-8222-222222222222";
const std::string kCleoId = "44444444-4444-4444-8444-444444444444";
const std::string kConfigText = R"(server {
  bindAddress = "127.0.0.1"
}
group "Stage" {}
client "Anna" {
  id = ")" + kAnnaId + R"("
  key "Stage" {}
  key "Ben" {}
}
client "Ben" {
  id = ")" + kBenId + R"("
  key "Stage" {}
}
client "Cleo" {
  id = ")" + kCleoId + R"("
  key "Stage" {}
}
)";
constexpr std::uint16_t kFrames = 32;
constexpr auto kOnlineWindow = 300ms;
#ifdef __linux__
const std::string kReconnectAddress = "127.0.0.2"; // the whole 127/8 is loopback on Linux only
#else
const std::string kReconnectAddress = "127.0.0.1";
#endif
constexpr auto kChunkPeriod = std::chrono::microseconds(2667);

// Polls until the condition holds or the timeout passes.
bool waitUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 3000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

// An RTP packet with L16 samples in network byte order.
std::vector<std::uint8_t> buildPacket(std::uint32_t ssrc, std::uint16_t sequence, std::uint32_t timestamp, std::int16_t sampleValue) {
    std::vector<std::uint8_t> packet{0x80, 96, static_cast<std::uint8_t>(sequence >> 8), static_cast<std::uint8_t>(sequence)};
    for (std::uint32_t word : {timestamp, ssrc}) {
        for (int shift = 24; shift >= 0; shift -= 8) packet.push_back(static_cast<std::uint8_t>(word >> shift));
    }
    for (std::uint16_t frameIndex = 0; frameIndex < kFrames; ++frameIndex) {
        auto bits = static_cast<std::uint16_t>(sampleValue);
        packet.push_back(static_cast<std::uint8_t>(bits >> 8));
        packet.push_back(static_cast<std::uint8_t>(bits));
    }
    return packet;
}

// A config and state file in a fresh temp directory, removed with the object.
struct TempConfigDir {
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
                                      ("interkom_e2e_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::string configPath = (directory / "server.hcl").string();

    TempConfigDir() {
        std::filesystem::create_directories(directory);
        std::ofstream(configPath) << kConfigText;
    }
    ~TempConfigDir() { std::filesystem::remove_all(directory); }
};

// The whole server as interkom-server runs it, on ephemeral loopback ports and its own control thread.
struct Server {
    TempConfigDir configDir;
    v2::ServerSettings settings;
    std::optional<v2::KeyStateDb> keyStateDb;
    asio::io_context controlIo;
    std::unique_ptr<v2::ServerAppV2> app;
    std::thread controlThread;
    mutable std::mutex logMutex;
    std::vector<std::string> logLines;

    Server() {
        v2::ServerLoadResult configLoadResult = v2::ServerConfigFile::loadFile(configDir.configPath);
        if (!configLoadResult.isOk()) std::cerr << *configLoadResult.error << "\n";
        CHECK(configLoadResult.isOk());
        settings = std::move(*configLoadResult.settings);
        v2::KeyStateLoadResult keyStateLoadResult = v2::KeyStateDb::loadFile(settings.getDbPath());
        CHECK(keyStateLoadResult.isOk());
        keyStateDb.emplace(std::move(*keyStateLoadResult.db));
        app = std::make_unique<v2::ServerAppV2>(
            controlIo, settings, *keyStateDb,
            v2::ServerAppV2Options{.configPath = configDir.configPath, .controlPort = 0, .rtpPort = 0, .configPollInterval = 20ms,
                                   .onlineWindow = kOnlineWindow, .isRealtime = false, .writeLog = [this](const std::string& line) {
                                       std::lock_guard lock(logMutex);
                                       logLines.push_back(line);
                                   }});
        CHECK(!app->start().has_value());
        controlThread = std::thread([this] { controlIo.run(); });
    }
    // How many log lines contain the text.
    int countLogLines(const std::string& text) const {
        std::lock_guard lock(logMutex);
        return static_cast<int>(std::ranges::count_if(logLines, [&](const std::string& line) { return line.find(text) != std::string::npos; }));
    }
    ~Server() {
        asio::post(controlIo, [this] {
            app->stop();
            controlIo.stop();
        });
        controlThread.join();
    }
};

// One client: a control socket, an RTP socket that sends a constant tone and records the mix it gets back.
class FakeClient {
public:
    FakeClient(const Server& server, std::string clientId, std::uint32_t ssrc, std::int16_t sampleValue)
        : clientId_(std::move(clientId)), ssrc_(ssrc), sampleValue_(sampleValue),
          controlEndpoint_(*resolveEndpoint("127.0.0.1", server.app->getControlPort())),
          rtpEndpoint_(*resolveEndpoint("127.0.0.1", server.app->getRtpPort())) {
        CHECK(controlSocket_.open("127.0.0.1", 0));
        CHECK(rtpSocket_.open("127.0.0.1", 0));
        rtpThread_ = std::thread([this] { runRtp(); });
    }
    ~FakeClient() {
        isStopping_.store(true);
        rtpThread_.join();
    }

    // Sends a request and returns the response's text after the frame id, e.g. "0~PING-1-2-0".
    std::string sendRequest(const std::string& command, std::vector<std::pair<std::string, std::string>> args, bool isSession = true) {
        if (isSession) {
            args.emplace_back("clientId", clientId_);
            args.emplace_back("instance", "i1");
        }
        const std::uint32_t frameId = nextFrameId_++;
        std::string text = "RAPTOR:2:" + std::to_string(frameId) + "|" + command + "-" + std::to_string(args.size());
        for (const auto& [key, value] : args) text += "~" + key + ":" + value;
        const std::string responsePrefix = "RAPTOR:2:" + std::to_string(frameId) + "|";
        CHECK(controlSocket_.sendTo(controlEndpoint_, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())));
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        std::array<std::uint8_t, 9000> buffer{};
        while (std::chrono::steady_clock::now() < deadline) {
            UdpEndpoint sourceEndpoint;
            const std::size_t size = controlSocket_.receive(buffer, sourceEndpoint, 100);
            const std::string datagram(reinterpret_cast<const char*>(buffer.data()), size);
            const bool isResponse = datagram.size() > responsePrefix.size() &&
                                    std::isdigit(static_cast<unsigned char>(datagram[responsePrefix.size()]));
            if (datagram.starts_with(responsePrefix) && isResponse) return datagram.substr(responsePrefix.size());
        }
        return "no response";
    }
    std::string registerSession() {
        return sendRequest("REGISTER-1-1",
                           {{"type", "desktop"}, {"clientId", clientId_}, {"ssrc", std::to_string(ssrc_)}, {"link", "ethernet"},
                            {"appVersion", "2.0.0"}, {"instance", "i1"}},
                           false);
    }
    std::string sendStateCommand(const std::string& command, const std::string& target) {
        return sendRequest(command, {{"target", target}});
    }

    // Stops all control and RTP datagrams.
    void goOutOfRange() { isPaused_.store(true); }
    // Starts control and RTP datagrams again from new ports on this address.
    void comeBackInRange(const std::string& address) {
        controlSocket_.close();
        CHECK(controlSocket_.open(address, 0));
        rtpAddress_ = address;
        isRtpPortChangeWanted_.store(true);
        isPaused_.store(false);
    }
    int getReceivedCount() const { return receivedCount_.load(); }
    // True once the latest mix packet holds the expected constant sample.
    bool hearsSample(int expectedSample) const {
        return waitUntil([&] { return firstSample_.load() == expectedSample && lastSample_.load() == expectedSample; });
    }
    // True when no mix packet arrives for a while.
    bool isSilent() const {
        std::this_thread::sleep_for(100ms);
        const int receivedCount = receivedCount_.load();
        std::this_thread::sleep_for(300ms);
        return receivedCount_.load() == receivedCount;
    }

private:
    // Sends one packet per chunk period and drains the mix that came back.
    void runRtp() {
        auto deadline = std::chrono::steady_clock::now();
        std::uint16_t sequence = 0;
        std::uint32_t timestamp = 0;
        std::array<std::uint8_t, 2048> buffer{};
        while (!isStopping_.load()) {
            if (isRtpPortChangeWanted_.exchange(false)) {
                rtpSocket_.close();
                CHECK(rtpSocket_.open(rtpAddress_, 0));
            }
            if (!isPaused_.load()) rtpSocket_.sendTo(rtpEndpoint_, buildPacket(ssrc_, sequence++, timestamp, sampleValue_));
            timestamp += kFrames;
            UdpEndpoint sourceEndpoint;
            while (std::size_t size = rtpSocket_.receive(buffer, sourceEndpoint, 0)) {
                RtpPacket packet;
                if (!parseRtpPacket(std::span(buffer.data(), size), packet) || packet.frames == 0) continue;
                firstSample_.store(packet.samples[0]);
                lastSample_.store(packet.samples[packet.frames - 1]);
                receivedCount_.fetch_add(1);
            }
            deadline += kChunkPeriod;
            std::this_thread::sleep_until(deadline);
        }
    }

    std::string clientId_;
    std::uint32_t ssrc_;
    std::int16_t sampleValue_;
    UdpEndpoint controlEndpoint_;
    UdpEndpoint rtpEndpoint_;
    UdpSocket controlSocket_;
    UdpSocket rtpSocket_;
    std::uint32_t nextFrameId_ = 1;
    std::atomic<bool> isStopping_{false};
    std::atomic<bool> isPaused_{false};
    std::atomic<bool> isRtpPortChangeWanted_{false};
    std::string rtpAddress_ = "127.0.0.1"; // written before isRtpPortChangeWanted_ is set
    std::atomic<int> firstSample_{0};
    std::atomic<int> lastSample_{0};
    std::atomic<int> receivedCount_{0};
    std::thread rtpThread_;
};

void testGroupTalkLeaveDimAndOutOfRange() {
    Server server;
    FakeClient anna(server, kAnnaId, 11, 1000);
    FakeClient ben(server, kBenId, 22, 2000);
    FakeClient cleo(server, kCleoId, 33, 4000);
    CHECK(anna.registerSession().starts_with("0~REGISTER-1-1-"));
    CHECK(ben.registerSession().starts_with("0~REGISTER-1-1-"));
    CHECK(cleo.registerSession().starts_with("0~REGISTER-1-1-"));
    CHECK(anna.isSilent());

    CHECK(anna.sendStateCommand("TALK-2-3", "Stage").starts_with("0~TALK-2-3-"));
    CHECK(ben.sendStateCommand("TALK-2-3", "Stage").starts_with("0~TALK-2-3-"));
    CHECK(anna.hearsSample(2000));
    CHECK(ben.hearsSample(1000));
    CHECK(cleo.hearsSample(3000));

    CHECK(anna.sendStateCommand("LEAVE-2-2", "Stage").starts_with("0~LEAVE-2-2-"));
    CHECK(anna.isSilent());

    // A direct talk lowers the rest of Ben's mix by dimDb, about a quarter.
    CHECK(cleo.sendStateCommand("TALK-2-3", "Stage").starts_with("0~TALK-2-3-"));
    CHECK(ben.hearsSample(1000 + 4000));
    CHECK(anna.sendStateCommand("TALK-2-3", "Ben").starts_with("0~TALK-2-3-"));
    CHECK(ben.hearsSample(1000 + 1000));
    CHECK(anna.sendStateCommand("TALK-STOP-2-4", "Ben").starts_with("0~TALK-STOP-2-4-"));
    CHECK(ben.hearsSample(1000 + 4000));

    CHECK(anna.sendStateCommand("JOIN-2-1", "Stage").starts_with("0~JOIN-2-1-"));
    CHECK(anna.hearsSample(2000 + 4000));

    // Out of range for longer than the online window: Anna's direct talk no longer dims Ben's mix.
    CHECK(anna.sendStateCommand("TALK-2-3", "Ben").starts_with("0~TALK-2-3-"));
    CHECK(ben.hearsSample(1000 + 1000));
    anna.goOutOfRange();
    std::this_thread::sleep_for(kOnlineWindow * 2);
    CHECK(ben.hearsSample(4000));

    // Back from new ports, and on Linux a new IP: the session moves and the mix follows.
    anna.comeBackInRange(kReconnectAddress);
    CHECK(anna.sendRequest("PING-1-2", {}) == "0~PING-1-2-0");
    CHECK(waitUntil([&] { return server.countLogLines("client Anna: moved") == 1; }));
    const int receivedCount = anna.getReceivedCount();
    CHECK(waitUntil([&] { return anna.getReceivedCount() > receivedCount + 10; }));
    CHECK(anna.hearsSample(2000 + 4000));
    CHECK(ben.hearsSample(1000 + 1000));
}

void testConfigFileChangeIsReloaded() {
    Server server;
    FakeClient anna(server, kAnnaId, 11, 1000);
    std::string changedConfigText = kConfigText + "group \"FOH\" {}\n";
    std::ofstream(server.configDir.configPath) << changedConfigText;
    CHECK(waitUntil([&] { return server.countLogLines("config: reloaded") == 1; }));
    CHECK(anna.registerSession().find("~groups:Stage,FOH~") != std::string::npos);

    std::ofstream(server.configDir.configPath) << "group {";
    CHECK(waitUntil([&] { return server.countLogLines("reload failed") == 1; }));
    std::this_thread::sleep_for(200ms);
    CHECK(server.countLogLines("reload") == 2);
}

} // namespace

int main() {
    testConfigFileChangeIsReloaded();
    testGroupTalkLeaveDimAndOutOfRange();
    std::cout << "server_e2e_test ok\n";
    return 0;
}
