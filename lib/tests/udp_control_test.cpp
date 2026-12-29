// v2 control transport: response cache, UDP datagrams, delivery modes and the WebSocket path.

#include "check.hpp"
#include "control/ResponseCache.hpp"

#include <asio.hpp>

#include <chrono>
#include <cstdio>
#include <string>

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
    cache.storeResponse(kSessionAnna, 1, "old", getTimeAt(0ms));
    cache.storeResponse(otherClient, 1, "other", getTimeAt(0ms));
    cache.storeResponse(restartedSession, 2, "new", getTimeAt(0ms));
    cache.clearOtherInstances(restartedSession);
    CHECK(!cache.findResponse(kSessionAnna, 1, getTimeAt(0ms)));
    CHECK(cache.findResponse(restartedSession, 2, getTimeAt(0ms)) == "new");
    CHECK(cache.findResponse(otherClient, 1, getTimeAt(0ms)) == "other");
}

} // namespace

int main() {
    testCacheReturnsStoredResponse();
    testCacheEntryExpires();
    testCacheDropsOldestOverLimit();
    testCacheClearsOtherInstances();
    std::puts("udp_control_test: all passed");
}
