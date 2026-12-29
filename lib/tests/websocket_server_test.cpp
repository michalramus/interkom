// WebSocket-only control server over real loopback TCP: close codes, limits, deadlines and slow readers.

#include "check.hpp"
#include "control/ControlServer.hpp"
#include "control/WebSocket.hpp"

#include <asio.hpp>

#include <array>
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

constexpr std::size_t kMaxMessageBytes = 8192;

const std::string kUpgradeRequest =
    "GET /raptor HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";

// Echoes every text message back; only touched on the server thread.
struct EchoSink : WebSocketMessageSink {
    ControlServer* server = nullptr;
    std::vector<ConnectionId> connectionIds;

    void onWebSocketMessage(ConnectionId connectionId, std::string text) override {
        connectionIds.push_back(connectionId);
        server->sendWebSocketText(connectionId, text);
    }
    void onWebSocketClosed(ConnectionId) override {}
};

ControlServerConfig makeConfig() {
    ControlServerConfig config;
    config.bindAddress = "127.0.0.1";
    config.controlPort = 0;
    config.tickInterval = 20ms;
    return config;
}

// A WebSocket-only server running on its own thread.
struct ServerFixture {
    asio::io_context serverIo;
    ControlServer server;
    EchoSink sink;
    std::thread serverThread;

    explicit ServerFixture(ControlServerConfig config = makeConfig()) : server(serverIo, std::move(config)) {
        sink.server = &server;
        server.startWebSocketOnly(sink, kMaxMessageBytes);
        serverThread = std::thread([this] { serverIo.run(); });
    }
    ~ServerFixture() {
        asio::post(serverIo, [this] {
            server.stop();
            serverIo.stop();
        });
        serverThread.join();
    }

    // Runs the function on the server thread and returns its result.
    template <typename Function>
    auto runOnServer(Function function) {
        std::packaged_task<decltype(function())()> task(std::move(function));
        auto taskResult = task.get_future();
        asio::post(serverIo, [&task] { task(); });
        return taskResult.get();
    }
    // Polls the condition on the server thread until it holds or the timeout passes.
    bool waitForServer(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 2000ms) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (runOnServer(condition)) return true;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }
};

// A blocking-style TCP client with timeouts.
struct TestClient {
    asio::io_context clientIo;
    asio::ip::tcp::socket socket{clientIo};
    std::string receivedBytes;
    bool isClosedByPeer = false;

    explicit TestClient(std::uint16_t port) { socket.connect({asio::ip::make_address("127.0.0.1"), port}); }

    void sendText(std::string_view text) { asio::write(socket, asio::buffer(text.data(), text.size())); }

    // Reads more bytes for up to the timeout; false once the peer closed.
    bool readSome(std::chrono::milliseconds timeout) {
        std::array<char, 4096> chunk{};
        std::size_t readCount = 0;
        bool isDone = false;
        clientIo.restart();
        socket.async_read_some(asio::buffer(chunk), [&](asio::error_code readError, std::size_t count) {
            isDone = true;
            if (readError) {
                isClosedByPeer = true;
            } else {
                readCount = count;
            }
        });
        clientIo.run_for(timeout);
        if (!isDone) {
            socket.cancel();
            clientIo.restart();
            clientIo.run();
        }
        receivedBytes.append(chunk.data(), readCount);
        return !isClosedByPeer;
    }

    // Reads until the peer closes; returns everything read, or nothing on timeout.
    std::optional<std::string> readUntilClosed(std::chrono::milliseconds timeout = 2000ms) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (!readSome(50ms)) return receivedBytes;
        }
        return std::nullopt;
    }
};

// A masked client frame with a payload of up to 65535 bytes.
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
    for (std::size_t index = 0; index < payload.size(); ++index) frame.push_back(static_cast<char>(payload[index] ^ mask[index % 4]));
    return frame;
}

// Reads one unmasked server frame; nothing on timeout or close.
std::optional<websocket::Message> readServerFrame(TestClient& client, std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::string& bytes = client.receivedBytes;
        if (bytes.size() >= 2) {
            std::size_t payloadLength = static_cast<unsigned char>(bytes[1]) & 0x7F;
            std::size_t headerLength = 2;
            bool isLengthKnown = payloadLength != 126 || bytes.size() >= 4;
            if (payloadLength == 126 && isLengthKnown) {
                payloadLength = (static_cast<unsigned char>(bytes[2]) << 8) | static_cast<unsigned char>(bytes[3]);
                headerLength = 4;
            }
            if (isLengthKnown && bytes.size() >= headerLength + payloadLength) {
                websocket::Message message;
                message.opcode = static_cast<unsigned char>(bytes[0]) & 0x0F;
                message.payload = bytes.substr(headerLength, payloadLength);
                bytes.erase(0, headerLength + payloadLength);
                return message;
            }
        }
        if (!client.readSome(50ms)) return std::nullopt;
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
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (client.receivedBytes.find("\r\n\r\n") == std::string::npos && std::chrono::steady_clock::now() < deadline) {
        CHECK(client.readSome(50ms));
    }
    std::string& bytes = client.receivedBytes;
    CHECK(bytes.rfind("HTTP/1.1 101 ", 0) == 0);
    CHECK(bytes.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);
    bytes.erase(0, bytes.find("\r\n\r\n") + 4);
}

// Sends one frame on an upgraded connection and checks the server's close code and the close after it.
void checkFrameClosesWith(const std::string& frame, std::uint16_t expectedCloseCode) {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(frame);
    std::optional<websocket::Message> response = readServerFrame(client);
    CHECK(response && getCloseCode(*response) == expectedCloseCode);
    CHECK(client.readUntilClosed().has_value());
}

void testTextMessageIsEchoed() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x81, "RAPTOR:2:1|PING-1-2-0"));
    std::optional<websocket::Message> response = readServerFrame(client);
    CHECK(response && response->opcode == websocket::opcode::kText && response->payload == "RAPTOR:2:1|PING-1-2-0");
}

void testCloseCodesOverSocket() {
    checkFrameClosesWith(makeMaskedFrame(0x88, std::string("\x03\xE8", 2)), websocket::closecode::kNormal);
    checkFrameClosesWith(makeMaskedFrame(0x88, std::string("\x03\xED", 2)), websocket::closecode::kProtocolError);
    checkFrameClosesWith(std::string("\x81\x02hi", 4), websocket::closecode::kProtocolError);
    checkFrameClosesWith(makeMaskedFrame(0x01, "RAPTOR:2:1|PI"), websocket::closecode::kUnsupportedData);
    checkFrameClosesWith(makeMaskedFrame(0x82, "x"), websocket::closecode::kUnsupportedData);
    checkFrameClosesWith(makeMaskedFrame(0x81, "\xC0\xAF"), websocket::closecode::kInvalidPayload);
    checkFrameClosesWith(makeMaskedFrame(0x81, std::string(kMaxMessageBytes + 1, 'a')), websocket::closecode::kMessageTooBig);
}

void testHeaderOverLimitGets400() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("GET /raptor HTTP/1.1\r\nX-Pad: " + std::string(9000, 'a'));
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->rfind("HTTP/1.1 400 ", 0) == 0);
}

void testRawPrefixIsClosed() {
    ServerFixture fixture;
    TestClient client(fixture.server.getLocalPort());
    client.sendText("RAPTOR:2:1|PING-1-2-0\n");
    std::optional<std::string> reply = client.readUntilClosed();
    CHECK(reply && reply->empty());
}

void testSlowReaderIsDropped() {
    ControlServerConfig config = makeConfig();
    config.maxQueuedWriteBytes = 64 * 1024;
    ServerFixture fixture(config);
    TestClient client(fixture.server.getLocalPort()); // never reads after the upgrade
    upgradeClient(client);
    client.sendText(makeMaskedFrame(0x81, "hello"));
    CHECK(fixture.waitForServer([&] { return fixture.sink.connectionIds.size() == 1; }));
    fixture.runOnServer([&] {
        const std::string bigText(10000, 'x');
        for (int messageIndex = 0; messageIndex < 100; ++messageIndex) {
            fixture.server.sendWebSocketText(fixture.sink.connectionIds[0], bigText);
        }
        return true;
    });
    CHECK(fixture.waitForServer([&] { return fixture.server.getConnectionCount() == 0; }));
}

void testSniffDeadlineClosesSilentAndStalledConnections() {
    ControlServerConfig config = makeConfig();
    config.sniffDeadline = 100ms;
    ServerFixture fixture(config);
    TestClient silentClient(fixture.server.getLocalPort());
    CHECK(silentClient.readUntilClosed().has_value());
    TestClient stalledClient(fixture.server.getLocalPort());
    stalledClient.sendText("GE"); // sniffing never completes
    CHECK(stalledClient.readUntilClosed().has_value());
    CHECK(fixture.waitForServer([&] { return fixture.server.getConnectionCount() == 0; }));
}

void testMaxConnectionsClosesExtraConnections() {
    ControlServerConfig config = makeConfig();
    config.maxConnections = 1;
    ServerFixture fixture(config);
    TestClient firstClient(fixture.server.getLocalPort());
    upgradeClient(firstClient);
    TestClient extraClient(fixture.server.getLocalPort());
    CHECK(extraClient.readUntilClosed().has_value());
    CHECK(fixture.runOnServer([&] { return fixture.server.getConnectionCount() == 1; }));
    firstClient.sendText(makeMaskedFrame(0x81, "still here"));
    std::optional<websocket::Message> response = readServerFrame(firstClient);
    CHECK(response && response->payload == "still here");
}

} // namespace

int main() {
    testTextMessageIsEchoed();
    testCloseCodesOverSocket();
    testHeaderOverLimitGets400();
    testRawPrefixIsClosed();
    testSlowReaderIsDropped();
    testSniffDeadlineClosesSilentAndStalledConnections();
    testMaxConnectionsClosesExtraConnections();
    std::cout << "websocket_server_test ok\n";
    return 0;
}
