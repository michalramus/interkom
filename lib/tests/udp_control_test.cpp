// v2 control transport: response cache, UDP datagrams, delivery modes and the WebSocket path.

#include "check.hpp"
#include "control/ResponseCache.hpp"
#include "control/UdpControlServer.hpp"

#include <asio.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace control;
using namespace std::chrono_literals;

const SessionKey kSessionAnna{"3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13", "9c4e7a1b5d2f8036"};

SteadyTime getTimeAt(std::chrono::milliseconds offset) {
    return SteadyTime{} + 1000s + offset;
}

void testCacheReturnsStoredResponse() {
    ResponseCache cache;
    CHECK(!cache.findResponse(kSessionAnna, 5, getTimeAt(0ms)));
    cache.storeResponse(kSessionAnna, 5, "RAPTOR:2:5|0~PING-1-2-0", getTimeAt(0ms));
    CHECK(cache.findResponse(kSessionAnna, 5, getTimeAt(100ms)) == "RAPTOR:2:5|0~PING-1-2-0");
    CHECK(!cache.findResponse(kSessionAnna, 6, getTimeAt(100ms)));
    SessionKey otherInstance{kSessionAnna.clientId, "0000000000000001"};
    CHECK(!cache.findResponse(otherInstance, 5, getTimeAt(100ms)));
    PeerRef peer = asio::ip::udp::endpoint(asio::ip::make_address("127.0.0.1"), 40000);
    CHECK(!cache.findResponse(peer, 5, getTimeAt(100ms)));
}

void testCacheEntryExpires() {
    ResponseCache cache;
    cache.storeResponse(kSessionAnna, 5, "five", getTimeAt(0ms));
    CHECK(cache.findResponse(kSessionAnna, 5, getTimeAt(9999ms)) == "five");
    CHECK(!cache.findResponse(kSessionAnna, 5, getTimeAt(10000ms)));
    cache.storeResponse(kSessionAnna, 6, "six", getTimeAt(0ms));
    cache.dropExpired(getTimeAt(10000ms));
    CHECK(cache.getEntryCount() == 0);
}

void testCacheDropsOldestOverLimit() {
    ResponseCache cache;
    for (std::uint32_t frameId = 1; frameId <= 65; ++frameId) {
        cache.storeResponse(kSessionAnna, frameId, std::to_string(frameId), getTimeAt(0ms));
    }
    CHECK(cache.getEntryCount() == 64);
    CHECK(!cache.findResponse(kSessionAnna, 1, getTimeAt(0ms)));
    CHECK(cache.findResponse(kSessionAnna, 2, getTimeAt(0ms)) == "2");
    CHECK(cache.findResponse(kSessionAnna, 65, getTimeAt(0ms)) == "65");
    PeerRef peer = asio::ip::udp::endpoint(asio::ip::make_address("127.0.0.1"), 40000);
    cache.storeResponse(peer, 1, "peer", getTimeAt(0ms));
    CHECK(cache.getEntryCount() == 65);
}

void testCacheClearsOtherInstances() {
    ResponseCache cache;
    SessionKey restartedSession{kSessionAnna.clientId, "0000000000000001"};
    SessionKey otherClient{"a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01", kSessionAnna.instance};
    cache.acceptInstance(kSessionAnna, getTimeAt(0ms));
    cache.storeResponse(kSessionAnna, 1, "old", getTimeAt(0ms));
    cache.storeResponse(otherClient, 1, "other", getTimeAt(0ms));
    cache.storeResponse(restartedSession, 2, "new", getTimeAt(0ms));
    cache.acceptInstance(restartedSession, getTimeAt(0ms));
    CHECK(!cache.findResponse(kSessionAnna, 1, getTimeAt(0ms)));
    CHECK(cache.findResponse(restartedSession, 2, getTimeAt(0ms)) == "new");
    CHECK(cache.findResponse(otherClient, 1, getTimeAt(0ms)) == "other");

    // The same instance again keeps its entries.
    cache.acceptInstance(restartedSession, getTimeAt(0ms));
    CHECK(cache.findResponse(restartedSession, 2, getTimeAt(0ms)) == "new");
}

void testCacheForgetsIdleInstances() {
    ResponseCache cache;
    cache.acceptInstance(kSessionAnna, getTimeAt(0ms));
    cache.storeResponse(kSessionAnna, 1, "old", getTimeAt(0ms));
    cache.dropExpired(getTimeAt(15s));
    CHECK(cache.getTrackedClientCount() == 1);

    // No entries for longer than the lifetime: the instance is forgotten.
    cache.dropExpired(getTimeAt(20s));
    CHECK(cache.getTrackedClientCount() == 0);
}

const std::string kIdsAnna = "~clientId:" + kSessionAnna.clientId + "~instance:" + kSessionAnna.instance;

std::string makePing(std::uint32_t frameId) {
    return "RAPTOR:2:" + std::to_string(frameId) + "|PING-1-2-2" + kIdsAnna;
}

// Answers every request with 0 and counts the calls; only touched on the server thread.
struct FakeHandler : PeerHandler {
    std::vector<std::pair<PeerRef, protocol::Frame>> receivedRequests;
    std::map<SessionKey, PeerRef> sessionPeers;
    std::vector<PeerRef> closedPeers;
    UdpControlServer* server = nullptr;
    bool isRegisterAccepted = true;
    int frameIdWrapCount = 0;

    std::optional<protocol::Frame> onRequest(const PeerRef& peer, const protocol::Frame& request) override {
        receivedRequests.emplace_back(peer, request);
        if (request.commandClass == 1 && request.commandId == 1 && isRegisterAccepted) {
            server->acceptSessionInstance(SessionKey{*request.getArg("clientId"), *request.getArg("instance")});
        }
        protocol::Frame response = protocol::makeResponse(request, 0);
        response.args.emplace_back("call", std::to_string(receivedRequests.size()));
        return response;
    }
    std::optional<PeerRef> getSessionPeer(const SessionKey& session) const override {
        auto peerIt = sessionPeers.find(session);
        if (peerIt == sessionPeers.end()) return std::nullopt;
        return peerIt->second;
    }
    void onPeerClosed(const PeerRef& peer) override { closedPeers.push_back(peer); }
    void onFrameIdsWrapped() override { ++frameIdWrapCount; }
};

// What a server request's callback got.
struct DeliveryResult {
    bool isCalled = false;
    std::optional<protocol::Frame> response;
};

// A server with a fake clock, running on its own thread.
struct ServerFixture {
    asio::io_context serverIo;
    asio::executor_work_guard<asio::io_context::executor_type> serverWorkGuard{serverIo.get_executor()};
    std::atomic<std::int64_t> clockMs{0};
    UdpControlServer server;
    FakeHandler handler;
    std::thread serverThread;

    explicit ServerFixture(std::uint32_t firstFrameId = 1) : server(serverIo, makeConfig(firstFrameId)) {
        handler.server = &server;
        server.start(handler);
        serverThread = std::thread([this] { serverIo.run(); });
    }

    ~ServerFixture() {
        asio::post(serverIo, [this] {
            server.stop();
            serverIo.stop();
        });
        serverThread.join();
    }

    UdpControlServerConfig makeConfig(std::uint32_t firstFrameId) {
        UdpControlServerConfig config;
        config.firstFrameId = firstFrameId;
        config.bindAddress = "127.0.0.1";
        config.controlPort = 0;
        config.pollInterval = 2ms;
        config.getNow = [this] { return getTimeAt(std::chrono::milliseconds(clockMs.load())); };
        return config;
    }

    // Runs fn on the server thread and returns its result.
    template <typename Function>
    auto runOnServer(Function fn) {
        std::packaged_task<decltype(fn())()> task(std::move(fn));
        auto taskResult = task.get_future();
        asio::post(serverIo, [&task] { task(); });
        return taskResult.get();
    }

    // Moves the fake clock; the poll timer sees it within its interval.
    void advanceClock(std::chrono::milliseconds step) { clockMs += step.count(); }

    // Polls the condition on the server thread until it holds or the timeout passes.
    template <typename Function>
    bool waitUntil(Function condition, std::chrono::milliseconds timeout = 2000ms) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (runOnServer(condition)) return true;
            std::this_thread::sleep_for(1ms);
        }
        return runOnServer(condition);
    }

    std::size_t getRequestCount() {
        return runOnServer([this] { return handler.receivedRequests.size(); });
    }

    void setSessionPeer(const SessionKey& session, std::optional<PeerRef> peer) {
        runOnServer([&] {
            if (peer) handler.sessionPeers.insert_or_assign(session, *peer);
            else handler.sessionPeers.erase(session);
            return true;
        });
    }

    // Sends a request to a session; the result fills in on the server thread.
    RequestHandle sendRequest(const SessionKey& session, protocol::Frame request, const std::shared_ptr<DeliveryResult>& result,
                              std::optional<protocol::Delivery> delivery = std::nullopt) {
        return runOnServer([&] {
            DeliveryCallback onResponse = [result](std::optional<protocol::Frame> response) {
                result->isCalled = true;
                result->response = std::move(response);
            };
            if (delivery) return server.sendRequest(session, std::move(request), *delivery, std::move(onResponse));
            return server.sendRequest(session, std::move(request), std::move(onResponse));
        });
    }

    bool isCalled(const std::shared_ptr<DeliveryResult>& result) {
        return runOnServer([&] { return result->isCalled; });
    }

    bool hasResponse(const std::shared_ptr<DeliveryResult>& result) {
        return runOnServer([&] { return result->response.has_value(); });
    }
};

// A UDP client on loopback.
struct UdpClient {
    asio::io_context clientIo;
    asio::ip::udp::socket socket{clientIo, asio::ip::udp::endpoint(asio::ip::make_address("127.0.0.1"), 0)};
    asio::ip::udp::endpoint serverEndpoint;

    explicit UdpClient(std::uint16_t port) : serverEndpoint(asio::ip::make_address("127.0.0.1"), port) { socket.non_blocking(true); }

    void sendText(std::string_view text) { socket.send_to(asio::buffer(text.data(), text.size()), serverEndpoint); }

    // The next datagram, or nothing on timeout.
    std::optional<std::string> receiveText(std::chrono::milliseconds timeout = 1000ms) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        std::vector<char> buffer(65536);
        while (std::chrono::steady_clock::now() < deadline) {
            asio::ip::udp::endpoint senderEndpoint;
            asio::error_code receiveError;
            std::size_t byteCount = socket.receive_from(asio::buffer(buffer), senderEndpoint, 0, receiveError);
            if (!receiveError) return std::string(buffer.data(), byteCount);
            std::this_thread::sleep_for(1ms);
        }
        return std::nullopt;
    }

    PeerRef getPeer() const { return socket.local_endpoint(); }
};

// The frame id of a frame's text.
std::uint32_t getFrameId(const std::optional<std::string>& text) {
    CHECK(text.has_value());
    protocol::DecodeResult decodedFrame = protocol::decodeDatagram(*text);
    CHECK(decodedFrame.isOk());
    return decodedFrame.frame->frameId;
}

protocol::Frame makeRequest(std::string command, std::uint32_t commandClass, std::uint32_t commandId) {
    protocol::Frame request;
    request.command = std::move(command);
    request.commandClass = commandClass;
    request.commandId = commandId;
    return request;
}

void testUdpRequestResponse() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    client.sendText(makePing(1));
    CHECK(client.receiveText() == "RAPTOR:2:1|0~PING-1-2-1~call:1");
    client.sendText(makePing(2) + "\n");
    CHECK(client.receiveText() == "RAPTOR:2:2|0~PING-1-2-1~call:2");
    client.sendText(makePing(3) + "\r\n");
    CHECK(client.receiveText() == "RAPTOR:2:3|0~PING-1-2-1~call:3");
    CHECK(fixture.runOnServer([&] { return fixture.handler.receivedRequests[0].first == client.getPeer(); }));
}

void testBadDatagrams() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    client.sendText(makePing(1) + std::string(9000, 'a'));
    std::optional<std::string> tooLong = client.receiveText();
    CHECK(tooLong && tooLong->rfind("RAPTOR:2:0|413~ERROR-0-0-1~error:", 0) == 0);
    client.sendText("hello");
    client.sendText("RAPTO");
    CHECK(!client.receiveText(100ms));
    client.sendText("RAPTOR:1:4|PING-1-2-1~clientId:a");
    CHECK(client.receiveText() == "RAPTOR:2:4|505~PING-1-2-2~error:version 1 not supported~versions:2");
    client.sendText("RAPTOR:2:5|TALKERS-2-6-0");
    std::optional<std::string> wrongDirection = client.receiveText();
    CHECK(wrongDirection && wrongDirection->rfind("RAPTOR:2:5|501~TALKERS-2-6-1~error:", 0) == 0);
    CHECK(fixture.getRequestCount() == 0);
}

void testDuplicateAnsweredFromCache() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    client.sendText(makePing(7));
    CHECK(client.receiveText() == "RAPTOR:2:7|0~PING-1-2-1~call:1");
    client.sendText(makePing(7) + "\n");
    CHECK(client.receiveText() == "RAPTOR:2:7|0~PING-1-2-1~call:1");
    CHECK(fixture.getRequestCount() == 1);

    // A request without ids is cached per peer address.
    client.sendText("RAPTOR:2:7|RELOAD-3-2-0");
    CHECK(client.receiveText() == "RAPTOR:2:7|0~RELOAD-3-2-1~call:2");
    client.sendText("RAPTOR:2:7|RELOAD-3-2-0");
    CHECK(client.receiveText() == "RAPTOR:2:7|0~RELOAD-3-2-1~call:2");
    UdpClient otherClient(fixture.server.getLocalPort());
    otherClient.sendText("RAPTOR:2:7|RELOAD-3-2-0");
    CHECK(otherClient.receiveText() == "RAPTOR:2:7|0~RELOAD-3-2-1~call:3");

    // A REGISTER with a new instance clears the old instance's entries.
    client.sendText("RAPTOR:2:8|REGISTER-1-1-2~clientId:" + kSessionAnna.clientId + "~instance:0000000000000001");
    CHECK(client.receiveText() == "RAPTOR:2:8|0~REGISTER-1-1-1~call:4");
    client.sendText(makePing(7));
    CHECK(client.receiveText() == "RAPTOR:2:7|0~PING-1-2-1~call:5");
}

void testRejectedRegisterKeepsCache() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    client.sendText(makePing(7));
    CHECK(client.receiveText() == "RAPTOR:2:7|0~PING-1-2-1~call:1");
    fixture.runOnServer([&] {
        fixture.handler.isRegisterAccepted = false;
        return true;
    });
    client.sendText("RAPTOR:2:8|REGISTER-1-1-2~clientId:" + kSessionAnna.clientId + "~instance:0000000000000001");
    CHECK(client.receiveText() == "RAPTOR:2:8|0~REGISTER-1-1-1~call:2");
    client.sendText(makePing(7));
    CHECK(client.receiveText() == "RAPTOR:2:7|0~PING-1-2-1~call:1");
}

void testCacheExpiresOnServer() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    client.sendText(makePing(3));
    CHECK(client.receiveText() == "RAPTOR:2:3|0~PING-1-2-1~call:1");
    fixture.advanceClock(9999ms);
    client.sendText(makePing(3));
    CHECK(client.receiveText() == "RAPTOR:2:3|0~PING-1-2-1~call:1");
    fixture.advanceClock(1ms);
    client.sendText(makePing(3));
    CHECK(client.receiveText() == "RAPTOR:2:3|0~PING-1-2-1~call:2");
}

std::string makeOkText(std::uint32_t frameId, std::string_view name) {
    return "RAPTOR:2:" + std::to_string(frameId) + "|0~" + std::string(name) + "-0";
}

void testResendDelivery() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), result);
    std::uint32_t firstFrameId = getFrameId(client.receiveText());
    fixture.advanceClock(999ms);
    CHECK(!client.receiveText(30ms));
    fixture.advanceClock(1ms);
    CHECK(getFrameId(client.receiveText()) == firstFrameId);
    fixture.advanceClock(1000ms);
    CHECK(getFrameId(client.receiveText()) == firstFrameId);
    CHECK(!fixture.isCalled(result));
    fixture.advanceClock(3000ms);
    CHECK(fixture.waitUntil([&] { return result->isCalled; }) && !fixture.hasResponse(result));
    CHECK(!client.receiveText(30ms));
    fixture.advanceClock(1000ms);
    CHECK(!client.receiveText(30ms));
    CHECK(fixture.runOnServer([&] { return fixture.server.getPendingRequestCount() == 0; }));
}

void testOnceDelivery() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), result, protocol::Delivery::Once);
    CHECK(client.receiveText().has_value());
    fixture.advanceClock(1000ms);
    CHECK(!client.receiveText(30ms));
    fixture.advanceClock(4000ms);
    CHECK(fixture.waitUntil([&] { return result->isCalled; }) && !fixture.hasResponse(result));
}

void testStateDelivery() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    RequestHandle requestHandle = fixture.sendRequest(kSessionAnna, makeRequest("TALK", 2, 3), result);
    std::uint32_t firstFrameId = getFrameId(client.receiveText());
    fixture.advanceClock(1000ms);
    std::uint32_t secondFrameId = getFrameId(client.receiveText());
    CHECK(secondFrameId > firstFrameId);
    CHECK(fixture.runOnServer([&] { return fixture.server.getLatestFrameId(requestHandle); }) == secondFrameId);
    fixture.advanceClock(6000ms);
    CHECK(getFrameId(client.receiveText()) > secondFrameId);
    CHECK(!fixture.isCalled(result));

    // A response to any attempt answers the request.
    client.sendText(makeOkText(secondFrameId, "TALK-2-3"));
    CHECK(fixture.waitUntil([&] { return result->response.has_value(); }));
    CHECK(fixture.runOnServer([&] { return result->response->frameId; }) == secondFrameId);
    fixture.advanceClock(1000ms);
    CHECK(!client.receiveText(30ms));
}

void testStateDeliveryForgetsOldAttempts() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("TALK", 2, 3), result);
    std::uint32_t firstFrameId = getFrameId(client.receiveText());
    std::uint32_t latestFrameId = firstFrameId;
    for (int resendCount = 0; resendCount < 16; ++resendCount) {
        fixture.advanceClock(1000ms);
        latestFrameId = getFrameId(client.receiveText());
    }

    // An attempt older than 15 s no longer answers the request.
    client.sendText(makeOkText(firstFrameId, "TALK-2-3"));
    client.sendText(makeOkText(latestFrameId, "TALK-2-3"));
    CHECK(fixture.waitUntil([&] { return result->response.has_value(); }));
    CHECK(fixture.runOnServer([&] { return result->response->frameId; }) == latestFrameId);
}

void testFrameIdWrapEndsSessions() {
    ServerFixture fixture(0xFFFFFFFEu);
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto firstResult = std::make_shared<DeliveryResult>();
    auto lastResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), firstResult);
    CHECK(getFrameId(client.receiveText()) == 0xFFFFFFFEu);
    CHECK(fixture.runOnServer([&] { return fixture.handler.frameIdWrapCount; }) == 0);
    fixture.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), lastResult);
    CHECK(getFrameId(client.receiveText()) == 0xFFFFFFFFu);

    // All sessions end and the ids restart at 1.
    CHECK(fixture.waitUntil([&] { return fixture.handler.frameIdWrapCount == 1; }));
    CHECK(fixture.isCalled(firstResult) && !fixture.hasResponse(firstResult));
    CHECK(fixture.isCalled(lastResult) && !fixture.hasResponse(lastResult));
    CHECK(fixture.runOnServer([&] { return fixture.server.getPendingRequestCount() == 0; }));
    auto restartedResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), restartedResult);
    CHECK(getFrameId(client.receiveText()) == 1u);
}

void testRequestSentFromWrapCallbackIsMatched() {
    ServerFixture fixture(0xFFFFFFFFu);
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto followUpResult = std::make_shared<DeliveryResult>();
    fixture.runOnServer([&] {
        fixture.server.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), [&](std::optional<protocol::Frame>) {
            fixture.server.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), [followUpResult](std::optional<protocol::Frame> response) {
                followUpResult->isCalled = true;
                followUpResult->response = std::move(response);
            });
        });
        return true;
    });
    CHECK(getFrameId(client.receiveText()) == 0xFFFFFFFFu);
    std::uint32_t followUpFrameId = getFrameId(client.receiveText());
    CHECK(followUpFrameId == 1u);

    // The request sent while all requests ended still gets its response.
    client.sendText("RAPTOR:2:1|0~SET-GAIN-4-2-0");
    CHECK(fixture.waitUntil([&] { return followUpResult->response.has_value(); }));
}

void testLatestDelivery() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto olderResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("TALKERS", 2, 6), olderResult);
    std::uint32_t olderFrameId = getFrameId(client.receiveText());
    fixture.advanceClock(1000ms);
    CHECK(getFrameId(client.receiveText()) == olderFrameId);
    fixture.advanceClock(6000ms);
    CHECK(getFrameId(client.receiveText()) == olderFrameId);
    CHECK(!fixture.isCalled(olderResult));

    // A newer message of the same command replaces the pending one.
    auto newerResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("TALKERS", 2, 6), newerResult);
    CHECK(fixture.isCalled(olderResult) && !fixture.hasResponse(olderResult));
    std::uint32_t newerFrameId = getFrameId(client.receiveText());
    CHECK(newerFrameId > olderFrameId);
    fixture.advanceClock(1000ms);
    CHECK(getFrameId(client.receiveText()) == newerFrameId);
    client.sendText(makeOkText(olderFrameId, "TALKERS-2-6"));
    client.sendText(makeOkText(newerFrameId, "TALKERS-2-6"));
    CHECK(fixture.waitUntil([&] { return newerResult->response.has_value(); }));
    CHECK(fixture.runOnServer([&] { return newerResult->response->frameId; }) == newerFrameId);
}

void testResponsesMatchedByFrameId() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto volumeResult = std::make_shared<DeliveryResult>();
    auto gainResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), volumeResult);
    fixture.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), gainResult);
    std::uint32_t volumeFrameId = getFrameId(client.receiveText());
    std::uint32_t gainFrameId = getFrameId(client.receiveText());
    client.sendText(makeOkText(4000, "SET-GAIN-4-2"));
    client.sendText(makeOkText(gainFrameId, "SET-GAIN-4-2"));
    CHECK(fixture.waitUntil([&] { return gainResult->response.has_value(); }));
    CHECK(!fixture.isCalled(volumeResult));
    client.sendText("RAPTOR:2:" + std::to_string(volumeFrameId) + "|422~SET-VOLUME-4-1-0");
    CHECK(fixture.waitUntil([&] { return volumeResult->response.has_value(); }));
    CHECK(fixture.runOnServer([&] { return volumeResult->response->responseCode == 422u; }));
}

void testMismatchedResponsesIgnored() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    UdpClient strangerClient(fixture.server.getLocalPort());
    UdpClient movedClient(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), result);
    std::uint32_t frameId = getFrameId(client.receiveText());
    auto getIgnoredCount = [&] { return fixture.runOnServer([&] { return fixture.server.getIgnoredResponseCount(); }); };

    // A response with another command name or from another peer does not answer.
    client.sendText(makeOkText(frameId, "SET-VOLUME-4-1"));
    CHECK(fixture.waitUntil([&] { return fixture.server.getIgnoredResponseCount() == 1; }));
    strangerClient.sendText(makeOkText(frameId, "SET-GAIN-4-2"));
    CHECK(fixture.waitUntil([&] { return fixture.server.getIgnoredResponseCount() == 2; }));
    CHECK(!fixture.isCalled(result));

    // After the session moved, the old and the new peer both answer.
    fixture.setSessionPeer(kSessionAnna, movedClient.getPeer());
    fixture.advanceClock(1000ms);
    CHECK(getFrameId(movedClient.receiveText()) == frameId);
    client.sendText(makeOkText(frameId, "SET-GAIN-4-2"));
    CHECK(fixture.waitUntil([&] { return result->response.has_value(); }));
    CHECK(getIgnoredCount() == 2);
}

void testRequestsFollowSessionPeer() {
    ServerFixture fixture;
    UdpClient firstClient(fixture.server.getLocalPort());
    UdpClient movedClient(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, firstClient.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), result);
    std::uint32_t frameId = getFrameId(firstClient.receiveText());
    fixture.setSessionPeer(kSessionAnna, movedClient.getPeer());
    fixture.advanceClock(1000ms);
    CHECK(getFrameId(movedClient.receiveText()) == frameId);
    CHECK(!firstClient.receiveText(30ms));

    // A session that is gone ends its requests.
    fixture.setSessionPeer(kSessionAnna, std::nullopt);
    CHECK(fixture.waitUntil([&] { return result->isCalled; }) && !fixture.hasResponse(result));
    auto noSessionResult = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), noSessionResult);
    CHECK(fixture.waitUntil([&] { return noSessionResult->isCalled; }));
}

void testCancelAndDropRequests() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto cancelledResult = std::make_shared<DeliveryResult>();
    auto droppedResult = std::make_shared<DeliveryResult>();
    RequestHandle cancelledHandle = fixture.sendRequest(kSessionAnna, makeRequest("JOIN", 2, 1), cancelledResult);
    fixture.sendRequest(kSessionAnna, makeRequest("LEAVE", 2, 2), droppedResult);
    CHECK(client.receiveText() && client.receiveText());
    fixture.runOnServer([&] {
        fixture.server.cancelRequest(cancelledHandle);
        fixture.server.dropSessionRequests(kSessionAnna);
        return true;
    });
    CHECK(!fixture.isCalled(cancelledResult));
    CHECK(fixture.isCalled(droppedResult) && !fixture.hasResponse(droppedResult));
    fixture.advanceClock(1000ms);
    CHECK(!client.receiveText(30ms));
}

void testCancelSuppressesCallbackWithoutPeer() {
    ServerFixture fixture;
    auto cancelledResult = std::make_shared<DeliveryResult>();
    auto keptResult = std::make_shared<DeliveryResult>();
    fixture.runOnServer([&] {
        auto makeCallback = [](const std::shared_ptr<DeliveryResult>& result) {
            return [result](std::optional<protocol::Frame> response) {
                result->isCalled = true;
                result->response = std::move(response);
            };
        };
        RequestHandle cancelledHandle = fixture.server.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), makeCallback(cancelledResult));
        fixture.server.sendRequest(kSessionAnna, makeRequest("SET-GAIN", 4, 2), makeCallback(keptResult));
        fixture.server.cancelRequest(cancelledHandle);
        return true;
    });
    CHECK(fixture.waitUntil([&] { return keptResult->isCalled; }));
    CHECK(!fixture.isCalled(cancelledResult));
}

void testStopEndsPendingRequests() {
    ServerFixture fixture;
    UdpClient client(fixture.server.getLocalPort());
    fixture.setSessionPeer(kSessionAnna, client.getPeer());
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), result);
    fixture.runOnServer([&] {
        fixture.server.stop();
        return true;
    });
    CHECK(fixture.isCalled(result) && !fixture.hasResponse(result));
    CHECK(fixture.runOnServer([&] { return fixture.server.getPendingRequestCount() == 0; }));
}

// A WebSocket client on the TCP port with the same number.
struct WebSocketClient {
    asio::io_context clientIo;
    asio::ip::tcp::socket socket{clientIo};
    std::string receivedBytes;
    bool isClosedByPeer = false;

    explicit WebSocketClient(std::uint16_t port) { socket.connect({asio::ip::make_address("127.0.0.1"), port}); }

    void sendBytes(std::string_view bytes) { asio::write(socket, asio::buffer(bytes.data(), bytes.size())); }

    void upgrade() {
        sendBytes("GET /raptor HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
        while (receivedBytes.find("\r\n\r\n") == std::string::npos) CHECK(readMore(1000ms));
        CHECK(receivedBytes.rfind("HTTP/1.1 101 ", 0) == 0);
        receivedBytes.erase(0, receivedBytes.find("\r\n\r\n") + 4);
    }

    // Sends one masked frame with this first byte.
    void sendFrame(std::uint8_t firstByte, std::string_view payload) {
        std::string frame(1, static_cast<char>(firstByte));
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
        sendBytes(frame);
    }

    void sendText(std::string_view text) { sendFrame(0x81, text); }

    // Reads what arrives within the timeout; false on timeout or close.
    bool readMore(std::chrono::milliseconds timeout) {
        std::array<char, 4096> chunk{};
        std::size_t readCount = 0;
        bool isDone = false;
        clientIo.restart();
        socket.async_read_some(asio::buffer(chunk), [&](asio::error_code readError, std::size_t byteCount) {
            isDone = true;
            if (!readError) readCount = byteCount;
            else if (readError != asio::error::operation_aborted) isClosedByPeer = true;
        });
        clientIo.run_for(timeout);
        if (!isDone) {
            socket.cancel();
            clientIo.restart();
            clientIo.run();
        }
        receivedBytes.append(chunk.data(), readCount);
        return readCount > 0;
    }

    // The next server frame as opcode and payload, or nothing on timeout or close.
    std::optional<std::pair<std::uint8_t, std::string>> readFrame(std::chrono::milliseconds timeout = 1000ms) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true) {
            if (receivedBytes.size() >= 2) {
                std::size_t payloadLength = static_cast<unsigned char>(receivedBytes[1]) & 0x7F;
                std::size_t headerLength = 2;
                if (payloadLength == 126 && receivedBytes.size() >= 4) {
                    payloadLength = (static_cast<std::size_t>(static_cast<unsigned char>(receivedBytes[2])) << 8) | static_cast<unsigned char>(receivedBytes[3]);
                    headerLength = 4;
                }
                if (payloadLength != 126 && receivedBytes.size() >= headerLength + payloadLength) {
                    std::uint8_t frameOpcode = static_cast<unsigned char>(receivedBytes[0]) & 0x0F;
                    std::string payload = receivedBytes.substr(headerLength, payloadLength);
                    receivedBytes.erase(0, headerLength + payloadLength);
                    return std::make_pair(frameOpcode, payload);
                }
            }
            if (isClosedByPeer || std::chrono::steady_clock::now() >= deadline) return std::nullopt;
            readMore(20ms);
        }
    }

    std::optional<std::string> readText(std::chrono::milliseconds timeout = 1000ms) {
        auto frame = readFrame(timeout);
        if (!frame || frame->first != 0x1) return std::nullopt;
        return frame->second;
    }
};

void testWebSocketRequestReachesHandler() {
    ServerFixture fixture;
    WebSocketClient client(fixture.server.getLocalPort());
    client.upgrade();
    client.sendText(makePing(1));
    CHECK(client.readText() == "RAPTOR:2:1|0~PING-1-2-1~call:1");
    client.sendText(makePing(2) + "\r\n");
    CHECK(client.readText() == "RAPTOR:2:2|0~PING-1-2-1~call:2");
    client.sendText(makePing(2));
    CHECK(client.readText() == "RAPTOR:2:2|0~PING-1-2-1~call:2");
    client.sendText("RAPTOR:2:3|PING-1-2-1~clientId:a\rb");
    std::optional<std::string> badFrame = client.readText();
    CHECK(badFrame && badFrame->find("|400~") != std::string::npos);
    CHECK(fixture.getRequestCount() == 2);
    CHECK(fixture.runOnServer([&] { return std::holds_alternative<WebSocketPeer>(fixture.handler.receivedRequests[0].first); }));
}

void testWebSocketCarriesServerRequests() {
    ServerFixture fixture;
    WebSocketClient client(fixture.server.getLocalPort());
    client.upgrade();
    client.sendText(makePing(1));
    CHECK(client.readText().has_value());
    PeerRef webSocketPeer = fixture.runOnServer([&] { return fixture.handler.receivedRequests[0].first; });
    fixture.setSessionPeer(kSessionAnna, webSocketPeer);
    auto result = std::make_shared<DeliveryResult>();
    fixture.sendRequest(kSessionAnna, makeRequest("SET-VOLUME", 4, 1), result);
    std::optional<std::string> request = client.readText();
    std::uint32_t frameId = getFrameId(request);

    // TCP does not lose frames, so nothing is resent.
    fixture.advanceClock(1000ms);
    CHECK(!client.readText(50ms));
    client.sendText(makeOkText(frameId, "SET-VOLUME-4-1"));
    CHECK(fixture.waitUntil([&] { return result->response.has_value(); }));

    client.sendFrame(0x88, std::string("\x03\xE8", 2));
    std::optional<std::pair<std::uint8_t, std::string>> closeFrame = client.readFrame();
    CHECK(closeFrame && closeFrame->first == 0x8);
    CHECK(fixture.waitUntil([&] { return !fixture.handler.closedPeers.empty(); }));
    CHECK(fixture.runOnServer([&] { return fixture.handler.closedPeers == std::vector<PeerRef>{webSocketPeer}; }));
}

void testTcpCarriesOnlyWebSocket() {
    ServerFixture fixture;
    WebSocketClient rawClient(fixture.server.getLocalPort());
    rawClient.sendBytes(makePing(1) + "\n");
    CHECK(!rawClient.readFrame(500ms));
    CHECK(rawClient.isClosedByPeer && rawClient.receivedBytes.empty());
    CHECK(fixture.getRequestCount() == 0);

    WebSocketClient client(fixture.server.getLocalPort());
    client.upgrade();
    client.sendText(makePing(1) + std::string(9000, 'a'));
    std::optional<std::pair<std::uint8_t, std::string>> closeFrame = client.readFrame();
    CHECK(closeFrame && closeFrame->first == 0x8 && closeFrame->second.substr(0, 2) == std::string("\x03\xF1", 2));
}

} // namespace

int main() {
    testCacheReturnsStoredResponse();
    testCacheEntryExpires();
    testCacheDropsOldestOverLimit();
    testCacheClearsOtherInstances();
    testCacheForgetsIdleInstances();
    testUdpRequestResponse();
    testBadDatagrams();
    testDuplicateAnsweredFromCache();
    testRejectedRegisterKeepsCache();
    testCacheExpiresOnServer();
    testResendDelivery();
    testOnceDelivery();
    testStateDelivery();
    testStateDeliveryForgetsOldAttempts();
    testFrameIdWrapEndsSessions();
    testRequestSentFromWrapCallbackIsMatched();
    testLatestDelivery();
    testResponsesMatchedByFrameId();
    testMismatchedResponsesIgnored();
    testRequestsFollowSessionPeer();
    testCancelAndDropRequests();
    testCancelSuppressesCallbackWithoutPeer();
    testStopEndsPendingRequests();
    testWebSocketRequestReachesHandler();
    testWebSocketCarriesServerRequests();
    testTcpCarriesOnlyWebSocket();
    std::puts("udp_control_test: all passed");
}
