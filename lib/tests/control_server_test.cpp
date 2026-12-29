// Control server over real loopback TCP: sniffing, framing errors, REGISTER, PING, BYE, replacement, server requests.

#include "check.hpp"
#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "control/WebSocket.hpp"

#include <asio.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace control;
using namespace std::chrono_literals;

const std::string kUuidAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kUuidBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
const std::string kUuidStranger = "7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f";

std::string makeRegisterLine(std::uint32_t frameId, const std::string& clientId, std::uint32_t ssrc) {
    return "RAPTOR:1:" + std::to_string(frameId) + "|REGISTER-1-1-7~type:desktop~clientId:" + clientId +
           "~rtpPort:40000~ssrc:" + std::to_string(ssrc) + "~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036\n";
}

std::string makePingLine(std::uint32_t frameId, const std::string& clientId) {
    return "RAPTOR:1:" + std::to_string(frameId) + "|PING-1-2-1~clientId:" + clientId + "\n";
}

// Records hook calls; only touched on the server thread.
struct FakeHooks : ServerHooks {
    std::vector<std::string> startedClients;
    std::vector<std::pair<std::string, SessionEndReason>> endedSessions;
    std::vector<std::string> unknownClients;

    void onSessionStarted(const Session& session) override { startedClients.push_back(session.clientId); }
    void onSessionEnded(const Session& session, SessionEndReason reason) override {
        endedSessions.emplace_back(session.clientId, reason);
    }
    FrameArgs buildRegisterResponseArgs(const Session& session) override {
        if (!session.isKnown) return {{"known", "0"}, {"name", ""}};
        return {{"known", "1"}, {"name", "Anna: stage|left"}};
    }
    void onUnknownClient(const Session& session) override { unknownClients.push_back(session.clientId); }
};

// A server with its protocol running on its own thread.
struct ServerFixture {
    asio::io_context serverIo;
    std::atomic<std::int64_t> clockSeconds{1000};
    ControlServer server;
    SessionRegistry registry;
    FakeHooks hooks;
    ServerProtocol protocol;
    std::thread serverThread;

    explicit ServerFixture(ControlServerConfig config = ControlServerConfig{"127.0.0.1", 0, 300ms, 20ms})
        : server(serverIo, std::move(config)),
          registry(300s, [](const std::string& clientId) { return clientId != kUuidStranger; }),
          protocol(server, registry, hooks, 5004, [this] { return SteadyTime{} + std::chrono::seconds(clockSeconds.load()); }) {
        server.start(protocol);
        serverThread = std::thread([this] { serverIo.run(); });
    }

    ~ServerFixture() {
        asio::post(serverIo, [this] {
            server.stop();
            serverIo.stop();
        });
        serverThread.join();
    }

    // Runs fn on the server thread and returns its result.
    template <typename Function>
    auto runOnServer(Function fn) {
        std::packaged_task<decltype(fn())()> task(std::move(fn));
        auto taskResult = task.get_future();
        asio::post(serverIo, [&task] { task(); });
        return taskResult.get();
    }

    // Polls fn on the server thread until it is true or the timeout passes.
    bool waitForServer(const std::function<bool()>& fn, std::chrono::milliseconds timeout = 2000ms) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (runOnServer(fn)) return true;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }
};

// A blocking-style client with timeouts.
struct TestClient {
    asio::io_context clientIo;
    asio::ip::tcp::socket socket{clientIo};
    std::string receivedBytes;
    bool isClosedByPeer = false;

    explicit TestClient(std::uint16_t port) { socket.connect({asio::ip::make_address("127.0.0.1"), port}); }

    void sendText(std::string_view text) { asio::write(socket, asio::buffer(text.data(), text.size())); }

    // The next line without LF; nothing on timeout or close.
    std::optional<std::string> readLine(std::chrono::milliseconds timeout = 2000ms) {
        std::optional<std::size_t> lineLength;
        bool isDone = false;
        clientIo.restart();
        asio::async_read_until(socket, asio::dynamic_buffer(receivedBytes), '\n', [&](asio::error_code readError, std::size_t length) {
            isDone = true;
            if (!readError) {
                lineLength = length;
            } else if (readError == asio::error::eof || readError == asio::error::connection_reset) {
                isClosedByPeer = true;
            }
        });
        clientIo.run_for(timeout);
        if (!isDone) {
            socket.cancel();
            clientIo.restart();
            clientIo.run();
        }
        if (!lineLength) return std::nullopt;
        std::string line = receivedBytes.substr(0, *lineLength - 1);
        receivedBytes.erase(0, *lineLength);
        return line;
    }

    // Reads until the peer closes; returns everything read, or nothing on timeout.
    std::optional<std::string> readUntilClosed(std::chrono::milliseconds timeout = 2000ms) {
        bool isDone = false;
        clientIo.restart();
        asio::async_read(socket, asio::dynamic_buffer(receivedBytes), [&](asio::error_code readError, std::size_t) {
            isDone = true;
            if (readError == asio::error::eof || readError == asio::error::connection_reset) isClosedByPeer = true;
        });
        clientIo.run_for(timeout);
        if (!isDone) {
            socket.cancel();
            clientIo.restart();
            clientIo.run();
        }
        if (!isClosedByPeer) return std::nullopt;
        return receivedBytes;
    }
};

void registerClient(TestClient& client, const std::string& clientId, std::uint32_t ssrc) {
    client.sendText(makeRegisterLine(1, clientId, ssrc));
    std::optional<std::string> response = client.readLine();
    CHECK(response.has_value());
    CHECK(response->rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
}

void testRegisterResponseFormat() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText(makeRegisterLine(1, kUuidAnna, 2864434397u));
    CHECK(client.readLine() == "RAPTOR:1:1|0~REGISTER-1-1-4~serverRtpPort:5004~versions:1~known:1~name:Anna\\c stage\\pleft");
    CHECK(fixture.runOnServer([&] { return fixture.hooks.startedClients == std::vector<std::string>{kUuidAnna}; }));
    CHECK(fixture.runOnServer([&] { return fixture.hooks.unknownClients.empty(); }));
    CHECK(fixture.runOnServer([&] { return fixture.registry.findSession(kUuidAnna)->peerAddress == "127.0.0.1"; }));
}

void testUnknownClientRegisters() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText(makeRegisterLine(1, kUuidStranger, 5));
    CHECK(client.readLine() == "RAPTOR:1:1|0~REGISTER-1-1-4~serverRtpPort:5004~versions:1~known:0~name:");
    CHECK(fixture.runOnServer([&] { return fixture.hooks.unknownClients == std::vector<std::string>{kUuidStranger}; }));
}

void testRegisterErrors() {
    ServerFixture fixture;
    TestClient annaClient(fixture.server.getLocalPort());
    registerClient(annaClient, kUuidAnna, 111);
    TestClient benClient(fixture.server.getLocalPort());
    benClient.sendText(makeRegisterLine(1, kUuidBen, 111));
    CHECK(benClient.readLine() == "RAPTOR:1:1|409~REGISTER-1-1-1~error:ssrc in use");
    benClient.sendText("RAPTOR:1:2|REGISTER-1-1-1~type:desktop\n");
    CHECK(benClient.readLine() == "RAPTOR:1:2|422~REGISTER-1-1-1~error:missing clientId");
    benClient.sendText(makeRegisterLine(3, kUuidBen, 0));
    CHECK(benClient.readLine() == "RAPTOR:1:3|422~REGISTER-1-1-1~error:bad ssrc");
    CHECK(fixture.runOnServer([&] { return fixture.registry.getSessionCount() == 1; }));
}

void testPing() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText(makePingLine(1, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:1|440~PING-1-2-1~error:no session for this connection");
    registerClient(client, kUuidAnna, 111);
    client.sendText(makePingLine(2, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:2|0~PING-1-2-0");
    client.sendText(makePingLine(3, kUuidBen));
    CHECK(client.readLine() == "RAPTOR:1:3|440~PING-1-2-1~error:no session for this connection");
    client.sendText("RAPTOR:1:4|PING-1-2-0\n");
    CHECK(client.readLine() == "RAPTOR:1:4|422~PING-1-2-1~error:missing clientId");
}

void testGarbageClosesSilently() {
    ServerFixture fixture;
    for (const char* garbage : {"HELLO\n", "RAPTOX:1:1|PING-1-2-0\n", "GEt /\r\n", "raptor:"}) {
        TestClient client(fixture.server.getLocalPort());
        client.sendText(garbage);
        CHECK(client.readUntilClosed() == std::string());
    }
}

void testPrefixArrivingInPieces() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAP");
    CHECK(!client.readLine(100ms).has_value());
    CHECK(!client.isClosedByPeer);
    client.sendText("TOR:1:1|PING-1-2-0\n");
    CHECK(client.readLine() == "RAPTOR:1:1|440~PING-1-2-1~error:no session for this connection");
}

const std::string kUpgradeRequest =
    "GET /raptor HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";

// A masked client frame; the payload may be of any length.
std::string makeMaskedFrame(std::uint8_t firstByte, const std::string& payload) {
    std::string frame;
    frame.push_back(static_cast<char>(firstByte));
    if (payload.size() <= 125) {
        frame.push_back(static_cast<char>(0x80 | payload.size()));
    } else {
        frame.push_back(static_cast<char>(0x80 | 126));
        frame.push_back(static_cast<char>(payload.size() >> 8));
        frame.push_back(static_cast<char>(payload.size() & 0xFF));
    }
    const char mask[4] = {0x0A, 0x0B, 0x0C, 0x0D};
    frame.append(mask, 4);
    for (std::size_t i = 0; i < payload.size(); ++i) frame.push_back(static_cast<char>(payload[i] ^ mask[i % 4]));
    return frame;
}

std::string makeTextMessage(const std::string& text) { return makeMaskedFrame(0x81, text); }

// Reads one unmasked server frame; nothing on timeout or close.
std::optional<websocket::Message> readWsFrame(TestClient& client, std::chrono::milliseconds timeout = 2000ms) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::string& bytes = client.receivedBytes;
        if (bytes.size() >= 2) {
            std::size_t length = static_cast<unsigned char>(bytes[1]) & 0x7F;
            std::size_t headerLength = 2;
            if (length == 126 && bytes.size() >= 4) {
                length = (static_cast<unsigned char>(bytes[2]) << 8) | static_cast<unsigned char>(bytes[3]);
                headerLength = 4;
            }
            if (!(length == 126 && headerLength == 2) && bytes.size() >= headerLength + length) {
                websocket::Message message;
                message.opcode = static_cast<unsigned char>(bytes[0]) & 0x0F;
                message.payload = bytes.substr(headerLength, length);
                bytes.erase(0, headerLength + length);
                return message;
            }
        }
        std::array<char, 1024> chunk{};
        client.clientIo.restart();
        std::size_t readCount = 0;
        bool isDone = false;
        client.socket.async_read_some(asio::buffer(chunk), [&](asio::error_code readError, std::size_t count) {
            isDone = true;
            if (readError) client.isClosedByPeer = true;
            else readCount = count;
        });
        client.clientIo.run_for(50ms);
        if (!isDone) {
            client.socket.cancel();
            client.clientIo.restart();
            client.clientIo.run();
        }
        client.receivedBytes.append(chunk.data(), readCount);
        if (client.isClosedByPeer) return std::nullopt;
    }
    return std::nullopt;
}

std::uint16_t getCloseCode(const websocket::Message& message) {
    CHECK(message.opcode == websocket::opcode::kClose && message.payload.size() >= 2);
    return static_cast<std::uint16_t>((static_cast<unsigned char>(message.payload[0]) << 8) | static_cast<unsigned char>(message.payload[1]));
}

// Upgrades the connection and checks the 101 reply.
void upgradeClient(TestClient& client) {
    client.sendText(kUpgradeRequest);
    std::string& bytes = client.receivedBytes;
    while (bytes.find("\r\n\r\n") == std::string::npos) {
        std::array<char, 1024> chunk{};
        asio::error_code readError;
        client.socket.non_blocking(false);
        std::size_t count = client.socket.read_some(asio::buffer(chunk), readError);
        CHECK(!readError);
        bytes.append(chunk.data(), count);
    }
    CHECK(bytes.rfind("HTTP/1.1 101 ", 0) == 0);
    CHECK(bytes.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);
    bytes.erase(0, bytes.find("\r\n\r\n") + 4);
}

void testWebSocketRegisterAndPing() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    std::string registerLine = makeRegisterLine(1, kUuidAnna, 2864434397u);
    registerLine.pop_back();
    client.sendText(makeTextMessage(registerLine));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && response->opcode == websocket::opcode::kText);
    CHECK(response->payload == "RAPTOR:1:1|0~REGISTER-1-1-4~serverRtpPort:5004~versions:1~known:1~name:Anna\\c stage\\pleft");
    CHECK(fixture.runOnServer([&] { return fixture.hooks.startedClients == std::vector<std::string>{kUuidAnna}; }));
    // A trailing LF in a message is tolerated.
    client.sendText(makeTextMessage(makePingLine(2, kUuidAnna)));
    response = readWsFrame(client);
    CHECK(response && response->payload == "RAPTOR:1:2|0~PING-1-2-0");
}

void testWebSocketPingGetsPong() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x89, "beat"));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && response->opcode == websocket::opcode::kPong && response->payload == "beat");
}

void testWebSocketCloseIsEchoed() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x88, std::string("\x03\xE8", 2)));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1000);
    CHECK(client.readUntilClosed().has_value());
}

void testWebSocketInvalidUtf8ClosesWith1007() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeTextMessage("\xC0\xAF"));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1007);
    CHECK(client.readUntilClosed().has_value());
}

void testWebSocketBadCloseCodeClosesWith1002() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x88, std::string("\x03\xED", 2)));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1002);
}

void testWebSocketLineEndingsAreStripped() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    for (const char* ending : {"", "\n", "\r\n"}) {
        client.sendText(makeTextMessage(std::string("RAPTOR:1:1|PING-1-2-0") + ending));
        std::optional<websocket::Message> response = readWsFrame(client);
        CHECK(response && response->payload == "RAPTOR:1:1|440~PING-1-2-1~error:no session for this connection");
    }
}

void testWebSocketStrayLineBreaksAreBadFrame() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    for (const char* text : {"RAPTOR:1:1|PING-1-2-0\nRAPTOR:1:2|PING-1-2-0", "RAPTOR:1:1|PING-1-2-0\r", "RAPTOR:1:1|PING-1-2-0\n\n", "RAPTOR:1:1|PI\rNG-1-2-0"}) {
        client.sendText(makeTextMessage(text));
        std::optional<websocket::Message> response = readWsFrame(client);
        CHECK(response && response->opcode == websocket::opcode::kText);
        CHECK(response && response->payload.rfind("RAPTOR:1:0|400~ERROR-0-0-", 0) == 0);
    }
}

void testWebSocketWrongPathGets404() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    std::string request = kUpgradeRequest;
    request.replace(request.find("/raptor"), 7, "/other");
    client.sendText(request);
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 404 ", 0) == 0);
}

void testWebSocketBadUpgradeGets400() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("GET /raptor HTTP/1.1\r\nHost: x\r\n\r\n");
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 400 ", 0) == 0);
}

void testWebSocketBytesAfterHttpErrorAreIgnored() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("GET /raptor HTTP/1.1\r\nX-Pad: " + std::string(9000, 'a'));
    client.sendText(std::string(500, 'b'));
    client.sendText("\r\n\r\n");
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 400 ", 0) == 0);
    CHECK(reply && reply->find("HTTP/1.1", 1) == std::string::npos);
}

void testWebSocketUnsupportedVersionGets426() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    std::string request = kUpgradeRequest;
    request.replace(request.find("Version: 13"), 11, "Version: 8");
    client.sendText(request);
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 426 ", 0) == 0);
    CHECK(reply && reply->find("Sec-WebSocket-Version: 13") != std::string::npos);
}

void testWebSocketFragmentedClosesWith1003() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x01, "RAPTOR:1:1|PI"));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1003);
    CHECK(client.readUntilClosed().has_value());
}

void testWebSocketBinaryClosesWith1003() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x82, "x"));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1003);
}

void testWebSocketOversizedClosesWith1009() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    std::string header = makeTextMessage("").substr(0, 2);
    header[1] = static_cast<char>(0x80 | 127);
    header.append(std::string("\0\0\0\0\0\x01\0\x01", 8)); // 65537 bytes
    client.sendText(header);
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1009);
}

void testWebSocketUnmaskedClosesWith1002() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(std::string("\x81\x02hi", 4));
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1002);
}

void testWebSocketServerCloseSendsNormalClose() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeTextMessage(makeRegisterLine(1, kUuidAnna, 77).substr(0, makeRegisterLine(1, kUuidAnna, 77).size() - 1)));
    CHECK(readWsFrame(client).has_value());
    fixture.runOnServer([&] {
        fixture.server.closeConnection(*fixture.registry.findSession(kUuidAnna)->connectionId);
        return 0;
    });
    std::optional<websocket::Message> response = readWsFrame(client);
    CHECK(response && getCloseCode(*response) == 1000);
    CHECK(client.readUntilClosed().has_value());
}

void testWebSocketHeaderOverLimitGets400() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("GET /raptor HTTP/1.1\r\nX-Pad: " + std::string(9000, 'a'));
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 400 ", 0) == 0);
}

void testWebSocketServerRequestIsTextFrame() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeTextMessage(makeRegisterLine(1, kUuidAnna, 77).substr(0, makeRegisterLine(1, kUuidAnna, 77).size() - 1)));
    CHECK(readWsFrame(client).has_value());
    fixture.runOnServer([&] {
        protocol::Frame request;
            request.command = "MUTE";
        request.commandClass = 2;
        request.commandId = 5;
        request.args.emplace_back("group", "stage");
        request.args.emplace_back("muted", "1");
        ConnectionId connectionId = *fixture.registry.findSession(kUuidAnna)->connectionId;
        fixture.server.sendRequest(connectionId, request, [](std::optional<protocol::Frame>) {});
        return 0;
    });
    std::optional<websocket::Message> pushed = readWsFrame(client);
    CHECK(pushed && pushed->opcode == websocket::opcode::kText);
    CHECK(pushed->payload.rfind("RAPTOR:1:1|MUTE-", 0) == 0);
    CHECK(pushed->payload.back() != '\n');
}

void testMalformedFrames() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAPTOR:1:17|MUTE-2-5-2~group:stage\n");
    CHECK(client.readLine() == "RAPTOR:1:17|400~MUTE-2-5-1~error:argc 2 but 1 args");
    client.sendText("RAPTOR:1:18|UNMUTE-2-5-0\n");
    CHECK(client.readLine() == "RAPTOR:1:18|400~UNMUTE-2-5-1~error:name does not match class and id");
    client.sendText("RAPTOR:1:19|MUTE-2-9-0\n");
    CHECK(client.readLine() == "RAPTOR:1:19|501~MUTE-2-9-1~error:unknown command");
    client.sendText("RAPTOR:1:20|mute\n");
    CHECK(client.readLine() == "RAPTOR:1:20|400~ERROR-0-0-1~error:bad name");
    client.sendText("RAPTOR:x|PING-1-2-0\n");
    CHECK(client.readLine() == "RAPTOR:1:0|400~ERROR-0-0-1~error:bad prefix");
    client.sendText("RAPTOR:1:21|SET-VOLUME-2-1-0\n");
    CHECK(client.readLine() == "RAPTOR:1:21|501~SET-VOLUME-2-1-1~error:not accepted from a client");
}

void testUnsupportedVersionCloses() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAPTOR:2:21|PING-1-2-0\n");
    CHECK(client.readLine() == "RAPTOR:1:21|505~PING-1-2-2~error:version 2 not supported~versions:1");
    CHECK(client.readUntilClosed().has_value());
}

void testTooLongLineThenResync() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAPTOR:1:5|PING-1-2-1~clientId:" + std::string(70000, 'a') + "\n" + makePingLine(6, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:0|413~ERROR-0-0-1~error:frame too long");
    CHECK(client.readLine() == "RAPTOR:1:6|440~PING-1-2-1~error:no session for this connection");
}

void testResponsesAreNotAnswered() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAPTOR:1:99|0~PING-1-2-0\nRAPTOR:1:98|0~MUTE-2-5-3\nRAPTOR:1:97|400~FOO-9\n" + makePingLine(7, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:7|440~PING-1-2-1~error:no session for this connection");
}

void testNotImplementedCommands() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    registerClient(client, kUuidAnna, 111);
    client.sendText("RAPTOR:1:2|MUTE-2-5-1~group:stage\n");
    CHECK(client.readLine() == "RAPTOR:1:2|501~MUTE-2-5-1~error:not implemented");
    client.sendText("RAPTOR:1:3|SEND-STOP-4-2-0\n");
    CHECK(client.readLine() == "RAPTOR:1:3|501~SEND-STOP-4-2-1~error:not implemented");
}

void testSecondConnectionReplacesFirst() {
    ServerFixture fixture;
    TestClient firstClient(fixture.server.getLocalPort());
    registerClient(firstClient, kUuidAnna, 111);
    TestClient secondClient(fixture.server.getLocalPort());
    registerClient(secondClient, kUuidAnna, 222);
    CHECK(firstClient.readUntilClosed().has_value());
    secondClient.sendText(makePingLine(2, kUuidAnna));
    CHECK(secondClient.readLine() == "RAPTOR:1:2|0~PING-1-2-0");
    CHECK(fixture.runOnServer([&] {
        return fixture.hooks.endedSessions.size() == 1 && fixture.hooks.endedSessions[0].second == SessionEndReason::Replaced &&
               fixture.hooks.startedClients.size() == 2 && fixture.registry.findSession(kUuidAnna)->ssrc == 222;
    }));
}

void testByeEndsSession() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    registerClient(client, kUuidAnna, 111);
    client.sendText("RAPTOR:1:2|BYE-1-3-1~clientId:" + kUuidAnna + "\n");
    CHECK(client.readLine() == "RAPTOR:1:2|0~BYE-1-3-0");
    client.sendText(makePingLine(3, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:3|440~PING-1-2-1~error:no session for this connection");
    client.sendText("RAPTOR:1:4|BYE-1-3-1~clientId:" + kUuidAnna + "\n");
    CHECK(client.readLine() == "RAPTOR:1:4|440~BYE-1-3-1~error:no session for this connection");
    CHECK(fixture.runOnServer([&] {
        return fixture.hooks.endedSessions.size() == 1 && fixture.hooks.endedSessions[0].second == SessionEndReason::Bye &&
               fixture.registry.getSessionCount() == 0;
    }));
}

void testTcpCloseKeepsSession() {
    ServerFixture fixture;
    {
        TestClient client(fixture.server.getLocalPort());
        registerClient(client, kUuidAnna, 111);
    }
    CHECK(fixture.waitForServer([&] { return fixture.server.getConnectionCount() == 0; }));
    CHECK(fixture.runOnServer([&] {
        const Session* session = fixture.registry.findSession(kUuidAnna);
        return session != nullptr && !session->connectionId.has_value() && fixture.hooks.endedSessions.empty();
    }));
}

void testExpiryClosesConnection() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    registerClient(client, kUuidAnna, 111);
    fixture.clockSeconds += 301;
    CHECK(client.readUntilClosed().has_value());
    CHECK(fixture.runOnServer([&] {
        return fixture.hooks.endedSessions.size() == 1 && fixture.hooks.endedSessions[0].second == SessionEndReason::Timeout &&
               fixture.registry.getSessionCount() == 0;
    }));
}

void testServerRequestResponseAndTimeout() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    registerClient(client, kUuidAnna, 111);
    std::promise<std::optional<protocol::Frame>> firstResponse;
    std::promise<std::optional<protocol::Frame>> secondResponse;
    auto sendBye = [&](std::promise<std::optional<protocol::Frame>>& responsePromise) {
        fixture.runOnServer([&] {
            protocol::Frame request;
            request.command = "BYE";
            request.commandClass = 1;
            request.commandId = 3;
            request.args = {{"clientId", kUuidAnna}, {"reason", "shutdown"}};
            ConnectionId connectionId = *fixture.registry.findSession(kUuidAnna)->connectionId;
            fixture.server.sendRequest(connectionId, request, [&responsePromise](std::optional<protocol::Frame> response) {
                responsePromise.set_value(std::move(response));
            });
            return true;
        });
    };
    sendBye(firstResponse);
    CHECK(client.readLine() == "RAPTOR:1:1|BYE-1-3-2~clientId:" + kUuidAnna + "~reason:shutdown");
    client.sendText("RAPTOR:1:1|0~BYE-1-3-0\n");
    std::optional<protocol::Frame> response = firstResponse.get_future().get();
    CHECK(response.has_value());
    CHECK(response->responseCode == 0u);

    auto secondFuture = secondResponse.get_future();
    sendBye(secondResponse);
    CHECK(client.readLine() == "RAPTOR:1:2|BYE-1-3-2~clientId:" + kUuidAnna + "~reason:shutdown");
    CHECK(secondFuture.wait_for(2s) == std::future_status::ready);
    CHECK(!secondFuture.get().has_value());
    // A late response to the timed-out request is ignored.
    client.sendText("RAPTOR:1:2|0~BYE-1-3-0\n" + makePingLine(2, kUuidAnna));
    CHECK(client.readLine() == "RAPTOR:1:2|0~PING-1-2-0");
}

void testPendingRequestFailsOnClose() {
    ServerFixture fixture;
    std::promise<std::optional<protocol::Frame>> responsePromise;
    auto responseFuture = responsePromise.get_future();
    {
        TestClient client(fixture.server.getLocalPort());
        registerClient(client, kUuidAnna, 111);
        fixture.runOnServer([&] {
            protocol::Frame request;
            request.command = "BYE";
            request.commandClass = 1;
            request.commandId = 3;
            request.args = {{"clientId", kUuidAnna}};
            fixture.server.sendRequest(*fixture.registry.findSession(kUuidAnna)->connectionId, request,
                                       [&responsePromise](std::optional<protocol::Frame> response) {
                                           responsePromise.set_value(std::move(response));
                                       });
            return true;
        });
        CHECK(client.readLine().has_value());
    }
    CHECK(responseFuture.wait_for(2s) == std::future_status::ready);
    CHECK(!responseFuture.get().has_value());
}

void testSlowReaderIsDropped() {
    ControlServerConfig config{"127.0.0.1", 0, 300ms, 20ms};
    config.maxQueuedWriteBytes = 64 * 1024;
    ServerFixture fixture(config);
    TestClient client(fixture.server.getLocalPort()); // never reads
    registerClient(client, kUuidAnna, 111);
    int unansweredRequestCount = 0;
    fixture.runOnServer([&] {
        ConnectionId connectionId = *fixture.registry.findSession(kUuidAnna)->connectionId;
        for (int requestIndex = 0; requestIndex < 100; ++requestIndex) {
            protocol::Frame request;
            request.command = "BYE";
            request.commandClass = 1;
            request.commandId = 3;
            request.args = {{"clientId", kUuidAnna}, {"reason", std::string(10000, 'x')}};
            fixture.server.sendRequest(connectionId, request, [&](std::optional<protocol::Frame>) { ++unansweredRequestCount; });
        }
        return true;
    });
    CHECK(fixture.waitForServer([&] { return fixture.server.getConnectionCount() == 0 && unansweredRequestCount > 0; }));
}

void testSniffDeadlineClosesSilentConnection() {
    ControlServerConfig config{"127.0.0.1", 0, 300ms, 20ms};
    config.sniffDeadline = 100ms;
    ServerFixture fixture(config);
    TestClient silentClient(fixture.server.getLocalPort());
    CHECK(silentClient.readUntilClosed().has_value());
    TestClient partialClient(fixture.server.getLocalPort());
    partialClient.sendText("RAPT");
    CHECK(partialClient.readUntilClosed().has_value());
}

void testSniffDeadlineClosesStalledHttpConnection() {
    ControlServerConfig config{"127.0.0.1", 0, 300ms, 20ms};
    config.sniffDeadline = 100ms;
    ServerFixture fixture(config);
    TestClient stalledClient(fixture.server.getLocalPort());
    stalledClient.sendText("GE"); // sniffing never completes
    CHECK(stalledClient.readUntilClosed().has_value());
    CHECK(fixture.waitForServer([&] { return fixture.server.getConnectionCount() == 0; }));
}

bool isIpv6Available() {
    asio::io_context probeIo;
    asio::error_code probeError;
    asio::ip::tcp::acceptor probeAcceptor(probeIo);
    probeAcceptor.open(asio::ip::tcp::v6(), probeError);
    if (probeError) return false;
    probeAcceptor.bind({asio::ip::address_v6::loopback(), 0}, probeError);
    return !probeError;
}

void testIpv6BindAcceptsIpv4Clients() {
    if (!isIpv6Available()) {
        std::cout << "skipped: no IPv6\n";
        return;
    }
    ServerFixture fixture(ControlServerConfig{"::", 0, 300ms, 20ms});
    TestClient ipv4Client(fixture.server.getLocalPort());
    registerClient(ipv4Client, kUuidAnna, 111);
}

void testRegisterDeadlineClosesSessionlessConnection() {
    ControlServerConfig config{"127.0.0.1", 0, 300ms, 20ms};
    config.registerDeadline = 100ms;
    ServerFixture fixture(config);
    TestClient idleClient(fixture.server.getLocalPort());
    idleClient.sendText(makePingLine(1, kUuidAnna));
    CHECK(idleClient.readLine().has_value());
    CHECK(idleClient.readUntilClosed().has_value());

    TestClient byeClient(fixture.server.getLocalPort());
    registerClient(byeClient, kUuidAnna, 111);
    std::this_thread::sleep_for(250ms);
    byeClient.sendText(makePingLine(2, kUuidAnna));
    CHECK(byeClient.readLine() == "RAPTOR:1:2|0~PING-1-2-0");
    byeClient.sendText("RAPTOR:1:3|BYE-1-3-1~clientId:" + kUuidAnna + "\n");
    CHECK(byeClient.readLine() == "RAPTOR:1:3|0~BYE-1-3-0");
    CHECK(byeClient.readUntilClosed().has_value());
}

void testMaxConnectionsClosesExtraConnections() {
    ControlServerConfig config{"127.0.0.1", 0, 300ms, 20ms};
    config.maxConnections = 1;
    ServerFixture fixture(config);
    TestClient firstClient(fixture.server.getLocalPort());
    registerClient(firstClient, kUuidAnna, 111);
    TestClient extraClient(fixture.server.getLocalPort());
    CHECK(extraClient.readUntilClosed().has_value());
    CHECK(fixture.runOnServer([&] { return fixture.server.getConnectionCount() == 1; }));
    firstClient.sendText(makePingLine(2, kUuidAnna));
    CHECK(firstClient.readLine() == "RAPTOR:1:2|0~PING-1-2-0");
}

// Counts ticks and stops the server from inside the first one.
struct StoppingHandler : ControlHandler {
    ControlServer* server = nullptr;
    int tickCount = 0;

    std::optional<protocol::Frame> onRequest(ConnectionId, const protocol::Frame&) override { return std::nullopt; }
    void onDisconnected(ConnectionId) override {}
    void onTick() override {
        ++tickCount;
        server->stop();
    }
};

void testStopFromTickStopsTicking() {
    asio::io_context io;
    ControlServer server(io, ControlServerConfig{"127.0.0.1", 0, 300ms, 10ms});
    StoppingHandler handler;
    handler.server = &server;
    server.start(handler);
    io.run_for(200ms);
    CHECK(handler.tickCount == 1);
}

} // namespace

int main() {
    testSniffDeadlineClosesSilentConnection();
    testSniffDeadlineClosesStalledHttpConnection();
    testIpv6BindAcceptsIpv4Clients();
    testRegisterDeadlineClosesSessionlessConnection();
    testMaxConnectionsClosesExtraConnections();
    testSlowReaderIsDropped();
    testStopFromTickStopsTicking();
    testRegisterResponseFormat();
    testUnknownClientRegisters();
    testRegisterErrors();
    testPing();
    testGarbageClosesSilently();
    testPrefixArrivingInPieces();
    testWebSocketRegisterAndPing();
    testWebSocketPingGetsPong();
    testWebSocketCloseIsEchoed();
    testWebSocketInvalidUtf8ClosesWith1007();
    testWebSocketBadCloseCodeClosesWith1002();
    testWebSocketLineEndingsAreStripped();
    testWebSocketStrayLineBreaksAreBadFrame();
    testWebSocketWrongPathGets404();
    testWebSocketBytesAfterHttpErrorAreIgnored();
    testWebSocketUnsupportedVersionGets426();
    testWebSocketBadUpgradeGets400();
    testWebSocketHeaderOverLimitGets400();
    testWebSocketFragmentedClosesWith1003();
    testWebSocketBinaryClosesWith1003();
    testWebSocketOversizedClosesWith1009();
    testWebSocketUnmaskedClosesWith1002();
    testWebSocketServerCloseSendsNormalClose();
    testWebSocketServerRequestIsTextFrame();
    testMalformedFrames();
    testUnsupportedVersionCloses();
    testTooLongLineThenResync();
    testResponsesAreNotAnswered();
    testNotImplementedCommands();
    testSecondConnectionReplacesFirst();
    testByeEndsSession();
    testTcpCloseKeepsSession();
    testExpiryClosesConnection();
    testServerRequestResponseAndTimeout();
    testPendingRequestFailsOnClose();
    std::cout << "control_server_test ok\n";
    return 0;
}
