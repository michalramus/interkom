// The whole server on loopback: TCP REGISTER, RTP in, each client's mix out, MUTE and BYE stop it.

#include "check.hpp"
#include "config/ConfigWatcher.hpp"
#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "mix/MixEngine.hpp"
#include "server/ServerControlHandler.hpp"
#include "server/ServerCore.hpp"
#include "server/ServerReloader.hpp"

#include <asio.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdint>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

const std::string kAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
const std::string kServerText = "client \"" + kAnna + "\" { name = \"Anna\" }\n" + "client \"" + kBen +
                                "\" { name = \"Ben\" }\n" + "group \"stage\" {\n  name = \"Stage\"\n  members = [\"" +
                                kAnna + "\", \"" + kBen + "\"]\n}\n";
constexpr std::uint16_t kFrames = 32;
constexpr auto kTickPeriod = std::chrono::microseconds(2667);

ServerSettings loadSettings() {
    ServerLoadResult loaded = ServerConfigFile::parse(kServerText, "server.hcl");
    CHECK(loaded.isOk());
    return *loaded.settings;
}

StateDb loadState() {
    StateLoadResult loaded = StateDb::parse("", "state.hcl");
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

// An RTP packet with L16 samples in network byte order.
std::vector<std::uint8_t> buildPacket(std::uint32_t ssrc, std::uint16_t sequence, std::uint32_t timestamp,
                                      std::int16_t sampleValue) {
    std::vector<std::uint8_t> packet{0x80, 96};
    packet.push_back(static_cast<std::uint8_t>(sequence >> 8));
    packet.push_back(static_cast<std::uint8_t>(sequence));
    for (std::uint32_t word : {timestamp, ssrc}) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            packet.push_back(static_cast<std::uint8_t>(word >> shift));
        }
    }
    for (std::uint16_t frameIndex = 0; frameIndex < kFrames; ++frameIndex) {
        auto bits = static_cast<std::uint16_t>(sampleValue);
        packet.push_back(static_cast<std::uint8_t>(bits >> 8));
        packet.push_back(static_cast<std::uint8_t>(bits));
    }
    return packet;
}

// A config file in a fresh temp directory, removed with the object.
struct TempConfigFile {
    std::filesystem::path directory = std::filesystem::temp_directory_path() / ("interkom_e2e_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::string path = (directory / "server.hcl").string();

    TempConfigFile() {
        std::filesystem::create_directories(directory);
        write(kServerText);
    }
    ~TempConfigFile() { std::filesystem::remove_all(directory); }
    void write(const std::string& text) const { std::ofstream(path, std::ios::trunc) << text; }
};

// The whole server as interkom-server runs it, on ephemeral loopback ports.
struct Server {
    TempConfigFile configFile;
    ConfigWatcher configWatcher{configFile.path, 100ms};
    ServerSettings settings = loadSettings();
    StateDb stateDb = loadState();
    RtpDemuxReceiver receiver{4};
    std::unique_ptr<MixEngine> engine;
    std::atomic<bool> isMixStopping{false};
    std::thread mixThread;
    asio::io_context controlIo;
    control::ControlServer controlServer{controlIo, control::ControlServerConfig{"127.0.0.1", 0, 300ms, 20ms}};
    control::SessionRegistry registry{300s, [this](const std::string& clientId) { return settings.findClient(clientId) != nullptr; }};
    std::unique_ptr<ServerCore> core;
    std::unique_ptr<control::ServerProtocol> protocol;
    std::unique_ptr<ServerCommands> commands;
    std::unique_ptr<ServerReloader> reloader;
    std::unique_ptr<ServerControlHandler> handler;
    std::thread controlThread;

    explicit Server(const std::string& rtpBindAddress = "127.0.0.1") {
        stateDb.setSaveFunction([](const hcl::HclDocument&, const std::string&) { return std::optional<hcl::HclError>{}; });
        CHECK(receiver.start(rtpBindAddress, 0));
        engine = std::make_unique<MixEngine>(receiver, MixEngineConfig{.audio = settings.audio});
        mixThread = std::thread([this] {
            const auto startTime = std::chrono::steady_clock::now();
            for (std::int64_t tick = 1; !isMixStopping.load(); ++tick) {
                std::this_thread::sleep_until(startTime + tick * kTickPeriod);
                engine->tick();
            }
        });
        core = std::make_unique<ServerCore>(settings, stateDb, *engine, ServerCoreOptions{.writeLog = [](const std::string&) {}});
        protocol = std::make_unique<control::ServerProtocol>(controlServer, registry, *core, receiver.getLocalPort(),
                                                             [] { return std::chrono::steady_clock::now(); });
        commands = std::make_unique<ServerCommands>(controlServer, registry, settings, stateDb, *core,
                                                    [] { return std::chrono::steady_clock::now(); });
        reloader = std::make_unique<ServerReloader>(
            settings, stateDb, *core, *commands, registry, controlServer,
            ServerReloaderOptions{.loadSettings = [this] { return ServerConfigFile::loadFile(configFile.path); },
                                  .hasConfigChanged = [this] { return configWatcher.hasChanged(); },
                                  .writeLog = [](const std::string&) {}});
        handler = std::make_unique<ServerControlHandler>(*protocol, *core, *commands, [this] { engine->releaseRetired(); },
                                                         reloader.get());
        controlServer.start(*handler);
        controlThread = std::thread([this] { controlIo.run(); });
    }

    // Runs the query on the control thread and returns its result.
    template <typename Query>
    auto runOnControl(Query query) {
        std::promise<decltype(query())> resultPromise;
        auto resultFuture = resultPromise.get_future();
        asio::post(controlIo, [&] { resultPromise.set_value(query()); });
        return resultFuture.get();
    }

    ~Server() {
        asio::post(controlIo, [this] {
            controlServer.stop();
            controlIo.stop();
        });
        controlThread.join();
        isMixStopping.store(true);
        mixThread.join();
        engine.reset();
        receiver.stop();
    }
};

// One fake client: a TCP control connection and a UDP socket for its RTP.
struct Client {
    std::string clientId;
    std::uint32_t ssrc = 0;
    std::int16_t sampleValue = 0;
    asio::io_context clientIo;
    asio::ip::tcp::socket controlSocket{clientIo};
    asio::ip::udp::socket rtpSocket{clientIo, asio::ip::udp::endpoint{asio::ip::make_address("127.0.0.1"), 0}};
    asio::ip::udp::endpoint serverRtpEndpoint;
    std::uint16_t sentSequence = 0;
    std::string receivedBytes;

    Client(std::string id, std::uint32_t clientSsrc, std::int16_t clientSample, const Server& server)
        : clientId(std::move(id)), ssrc(clientSsrc), sampleValue(clientSample),
          serverRtpEndpoint(asio::ip::make_address("127.0.0.1"), server.receiver.getLocalPort()) {
        controlSocket.connect({asio::ip::make_address("127.0.0.1"), server.controlServer.getLocalPort()});
        rtpSocket.non_blocking(true);
    }

    // Sends one request line and returns the response line, without LF.
    std::string sendRequest(const std::string& line) {
        asio::write(controlSocket, asio::buffer(line));
        const std::size_t lineLength = asio::read_until(controlSocket, asio::dynamic_buffer(receivedBytes), '\n');
        std::string response = receivedBytes.substr(0, lineLength - 1);
        receivedBytes.erase(0, lineLength);
        return response;
    }

    // Without a fixed port the server learns it from the client's RTP.
    std::string registerSession(bool hasFixedPort = true) {
        const std::string portArg = hasFixedPort ? "~rtpPort:" + std::to_string(rtpSocket.local_endpoint().port()) : "";
        return sendRequest("RAPTOR:1:1|REGISTER-1-1-" + std::string(hasFixedPort ? "7" : "6") + "~type:desktop~clientId:" +
                           clientId + portArg + "~ssrc:" + std::to_string(ssrc) +
                           "~link:ethernet~appVersion:2.0.0~instance:0123456789abcdef\n");
    }

    // An RTP packet without payload from the given socket.
    void sendKeepalive(asio::ip::udp::socket& socket) {
        std::vector<std::uint8_t> packet = buildPacket(ssrc, sentSequence++, 0, 0);
        packet.resize(12);
        asio::error_code sendError;
        socket.send_to(asio::buffer(packet), serverRtpEndpoint, 0, sendError);
    }

    void sendAudio() {
        const auto packet = buildPacket(ssrc, sentSequence, std::uint32_t{sentSequence} * kFrames, sampleValue);
        ++sentSequence;
        asio::error_code sendError;
        rtpSocket.send_to(asio::buffer(packet), serverRtpEndpoint, 0, sendError);
    }

    // First samples of the packets that arrived since the last call.
    std::vector<int> takeReceivedSamples() { return takeReceivedSamples(rtpSocket); }
    static std::vector<int> takeReceivedSamples(asio::ip::udp::socket& socket) {
        std::vector<int> receivedSamples;
        std::array<std::uint8_t, 2048> packet{};
        for (;;) {
            asio::error_code receiveError;
            const std::size_t length = socket.receive(asio::buffer(packet), 0, receiveError);
            if (receiveError) break;
            if (length >= 14) receivedSamples.push_back(static_cast<std::int16_t>((packet[12] << 8) | packet[13]));
        }
        return receivedSamples;
    }
};

// Sends audio from both clients for the duration and collects what each got back.
void exchangeAudio(Client& anna, Client& ben, std::chrono::milliseconds duration, std::vector<int>& annaSamples,
                   std::vector<int>& benSamples) {
    const auto startTime = std::chrono::steady_clock::now();
    for (std::int64_t tick = 1; std::chrono::steady_clock::now() - startTime < duration; ++tick) {
        anna.sendAudio();
        ben.sendAudio();
        for (int sample : anna.takeReceivedSamples()) annaSamples.push_back(sample);
        for (int sample : ben.takeReceivedSamples()) benSamples.push_back(sample);
        std::this_thread::sleep_until(startTime + tick * kTickPeriod);
    }
}

// Calls onTick once per tick period for the duration.
void runTicks(std::chrono::milliseconds duration, const std::function<void()>& onTick) {
    const auto startTime = std::chrono::steady_clock::now();
    for (std::int64_t tick = 1; std::chrono::steady_clock::now() - startTime < duration; ++tick) {
        onTick();
        std::this_thread::sleep_until(startTime + tick * kTickPeriod);
    }
}

void appendSamples(std::vector<int>& samples, const std::vector<int>& nextSamples) {
    samples.insert(samples.end(), nextSamples.begin(), nextSamples.end());
}

bool hasSample(const std::vector<int>& samples, int expectedSample) {
    return std::find(samples.begin(), samples.end(), expectedSample) != samples.end();
}

void testClientsHearEachOtherUntilBye() {
    Server server;
    Client anna{kAnna, 1001, 1000, server};
    Client ben{kBen, 1002, 2000, server};
    CHECK(anna.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    CHECK(ben.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);

    std::vector<int> annaSamples;
    std::vector<int> benSamples;
    exchangeAudio(anna, ben, 1000ms, annaSamples, benSamples);
    CHECK(hasSample(annaSamples, 2000));
    CHECK(hasSample(benSamples, 1000));
    CHECK(!hasSample(annaSamples, 1000) && !hasSample(benSamples, 2000));

    CHECK(anna.sendRequest("RAPTOR:1:2|BYE-1-3-1~clientId:" + kAnna + "\n") == "RAPTOR:1:2|0~BYE-1-3-0");
    exchangeAudio(anna, ben, 200ms, annaSamples, benSamples); // packets already in flight
    annaSamples.clear();
    benSamples.clear();
    exchangeAudio(anna, ben, 300ms, annaSamples, benSamples);
    CHECK(annaSamples.empty());
    CHECK(benSamples.empty());
}

void testMuteOverTcpSilencesClient() {
    Server server;
    Client anna{kAnna, 1001, 1000, server};
    Client ben{kBen, 1002, 2000, server};
    CHECK(anna.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    CHECK(ben.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    std::vector<int> annaSamples;
    std::vector<int> benSamples;
    exchangeAudio(anna, ben, 1000ms, annaSamples, benSamples);
    CHECK(hasSample(benSamples, 1000));

    CHECK(anna.sendRequest("RAPTOR:1:2|MUTE-2-5-1~group:stage\n") == "RAPTOR:1:2|0~MUTE-2-5-2~groups:stage~groups.stage.mute:1");
    exchangeAudio(anna, ben, 200ms, annaSamples, benSamples); // packets already in flight
    annaSamples.clear();
    benSamples.clear();
    exchangeAudio(anna, ben, 300ms, annaSamples, benSamples);
    CHECK(!hasSample(benSamples, 1000));
    CHECK(hasSample(annaSamples, 2000));
}

void testLearnedPortFollowsClient() {
    Server server;
    Client anna{kAnna, 1001, 1000, server};
    Client ben{kBen, 1002, 2000, server};
    CHECK(anna.registerSession(false).rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    CHECK(ben.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    std::vector<int> annaSamples;
    runTicks(300ms, [&] {
        ben.sendAudio();
        appendSamples(annaSamples, anna.takeReceivedSamples());
    });
    CHECK(annaSamples.empty());

    anna.sendKeepalive(anna.rtpSocket);
    runTicks(1000ms, [&] {
        ben.sendAudio();
        appendSamples(annaSamples, anna.takeReceivedSamples());
    });
    CHECK(hasSample(annaSamples, 2000));

    asio::ip::udp::socket movedSocket{anna.clientIo, asio::ip::udp::endpoint{asio::ip::make_address("127.0.0.1"), 0}};
    movedSocket.non_blocking(true);
    anna.sendKeepalive(movedSocket);
    runTicks(200ms, [&] { ben.sendAudio(); }); // packets already in flight
    anna.takeReceivedSamples();
    Client::takeReceivedSamples(movedSocket);
    annaSamples.clear();
    std::vector<int> movedSamples;
    runTicks(500ms, [&] {
        ben.sendAudio();
        appendSamples(annaSamples, anna.takeReceivedSamples());
        appendSamples(movedSamples, Client::takeReceivedSamples(movedSocket));
    });
    CHECK(annaSamples.empty());
    CHECK(hasSample(movedSamples, 2000));
}

// Packets with a client's SSRC from another IP are dropped and counted; skipped without a second local IP.
void testOtherIpIsRejected() {
    RtpDemuxReceiver probe{1};
    const bool hasIpv6 = probe.start("::", 0);
    probe.stop();
    const std::string strangerAddress = hasIpv6 ? "::1" : "127.0.0.2";
    asio::io_context strangerIo;
    asio::ip::udp::socket strangerSocket{strangerIo};
    asio::error_code bindError;
    strangerSocket.open(hasIpv6 ? asio::ip::udp::v6() : asio::ip::udp::v4());
    strangerSocket.bind({asio::ip::make_address(strangerAddress), 0}, bindError);
    if (bindError) {
        std::cout << "server_e2e: no second local IP, rejected-source test skipped\n";
        return;
    }
    Server server{hasIpv6 ? "::" : "127.0.0.1"};
    Client anna{kAnna, 1001, 1000, server};
    Client ben{kBen, 1002, 2000, server};
    CHECK(anna.registerSession(false).rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    CHECK(ben.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    anna.sendKeepalive(anna.rtpSocket);

    const asio::ip::udp::endpoint serverEndpoint{asio::ip::make_address(strangerAddress), server.receiver.getLocalPort()};
    std::vector<int> benSamples;
    std::uint16_t strangerSequence = 0;
    runTicks(500ms, [&] {
        const auto packet = buildPacket(anna.ssrc, strangerSequence, std::uint32_t{strangerSequence} * kFrames, 3000);
        ++strangerSequence;
        asio::error_code sendError;
        strangerSocket.send_to(asio::buffer(packet), serverEndpoint, 0, sendError);
        ben.sendAudio();
        appendSamples(benSamples, ben.takeReceivedSamples());
    });
    CHECK(!hasSample(benSamples, 3000));
    const std::uint64_t rejectedCount = server.runOnControl([&] { return server.engine->getRejectedPacketCount(kAnna); });
    CHECK(rejectedCount > 0 && rejectedCount <= strangerSequence);
    const std::optional<UdpEndpoint> annaEndpoint = server.runOnControl([&] { return server.core->getListenerEndpoint(kAnna); });
    CHECK(annaEndpoint.has_value() && RtpDemuxReceiver::getPort(*annaEndpoint) == anna.rtpSocket.local_endpoint().port());
}

// Reads lines from the control socket until one contains the text, or the time is up.
std::string readLineWith(Client& client, const std::string& part, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const std::size_t lineEnd = client.receivedBytes.find('\n');
        if (lineEnd == std::string::npos) {
            std::array<char, 4096> chunk{};
            asio::error_code readError;
            client.controlSocket.non_blocking(true);
            const std::size_t length = client.controlSocket.read_some(asio::buffer(chunk), readError);
            client.controlSocket.non_blocking(false);
            client.receivedBytes.append(chunk.data(), length);
            if (readError && readError != asio::error::would_block) break;
            std::this_thread::sleep_for(10ms);
            continue;
        }
        std::string line = client.receivedBytes.substr(0, lineEnd);
        client.receivedBytes.erase(0, lineEnd + 1);
        if (line.find(part) != std::string::npos) return line;
    }
    return {};
}

void testConfigFileEditSendsConfChg() {
    Server server;
    Client anna{kAnna, 1001, 1000, server};
    CHECK(anna.registerSession().rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);

    std::string editedText = kServerText;
    editedText.replace(editedText.find("\"Stage\""), 7, "\"Stage 2\"");
    server.configFile.write(editedText);
    const std::string confChgLine = readLineWith(anna, "|CONF-CHG-3-1-", 3000ms);
    CHECK(confChgLine.find("~groups.stage.name:Stage 2~") != std::string::npos);

    server.configFile.write(editedText + "grp \"x\" {}\n"); // invalid: nothing is sent
    CHECK(readLineWith(anna, "|CONF-CHG-3-1-", 1000ms).empty());
    CHECK(anna.sendRequest("RAPTOR:1:6|RELOAD-3-2-0\n").rfind("RAPTOR:1:6|460~RELOAD-3-2-1~error:", 0) == 0);
}

} // namespace

int main() {
    testClientsHearEachOtherUntilBye();
    testMuteOverTcpSilencesClient();
    testLearnedPortFollowsClient();
    testOtherIpIsRejected();
    testConfigFileEditSendsConfChg();
    std::cout << "server_e2e: all tests passed\n";
    return 0;
}
