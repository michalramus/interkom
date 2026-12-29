// v2 sessions: replace, SSRC conflicts, peer moves, expiry, online, keysRev and client frame ids.

#include "check.hpp"
#include "server/v2/SessionTableV2.hpp"

#include <cstdio>

namespace {

using namespace std::chrono_literals;
using control::PeerRef;
using control::SessionKey;
using control::SteadyTime;
using v2::SessionTableV2;
using v2::SessionV2;
using v2::StateKind;

const std::string kAnnaId = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBenId = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";

SteadyTime getTimeAt(std::chrono::milliseconds offset) {
    return SteadyTime{} + 1000s + offset;
}

PeerRef makePeer(const char* address, std::uint16_t port) {
    return asio::ip::udp::endpoint(asio::ip::make_address(address), port);
}

SessionV2 makeSession(const std::string& clientId, const std::string& instance, std::uint32_t ssrc, PeerRef peer) {
    SessionV2 session;
    session.key = {clientId, instance};
    session.name = clientId == kAnnaId ? "Anna" : "Ben";
    session.isKnown = true;
    session.ssrc = ssrc;
    session.peer = peer;
    return session;
}

const v2::LastRtpTimeFunction kNoRtp = [](const std::string&) { return std::optional<SteadyTime>{}; };

void testRegisterReplacesAndRefusesSsrcConflict() {
    SessionTableV2 table;
    CHECK(table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms)).isNewInstance);
    v2::RegisterOutcome conflict = table.registerSession(makeSession(kBenId, "j1", 7, makePeer("10.0.0.2", 1000)), getTimeAt(0ms));
    CHECK(conflict.isSsrcConflict && table.findSessionByClientId(kBenId) == nullptr);

    // The client's own old session never conflicts and is replaced.
    v2::RegisterOutcome replaced = table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1001)), getTimeAt(0ms));
    CHECK(!replaced.isSsrcConflict && !replaced.isNewInstance && replaced.endedSessions.size() == 1);
    CHECK(table.findSession({kAnnaId, "i1"}) != nullptr && table.findSessionByName("Anna") != nullptr);

    // A REGISTER from a peer that holds another client's session ends that one.
    v2::RegisterOutcome takeover = table.registerSession(makeSession(kBenId, "j1", 8, makePeer("10.0.0.1", 1001)), getTimeAt(0ms));
    CHECK(takeover.endedSessions.size() == 1 && takeover.endedSessions[0].key.clientId == kAnnaId);
    CHECK(table.findSessionByClientId(kAnnaId) == nullptr);
}

void testPeerMovesOnlyOnRisingFrameId() {
    SessionTableV2 table;
    table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms));
    std::uint64_t firstGeneration = table.findSessionByClientId(kAnnaId)->generation;
    CHECK(table.touchSession({kAnnaId, "i1"}, makePeer("10.0.0.1", 1000), 5, getTimeAt(0ms)) != nullptr);
    const SessionV2* moved = table.touchSession({kAnnaId, "i1"}, makePeer("10.0.0.1", 2000), 6, getTimeAt(0ms));
    CHECK(moved->peer == makePeer("10.0.0.1", 2000) && moved->generation == firstGeneration);

    // An older datagram from the old address never moves it back.
    CHECK(table.touchSession({kAnnaId, "i1"}, makePeer("10.0.0.1", 1000), 4, getTimeAt(0ms))->peer == makePeer("10.0.0.1", 2000));
    // A new IP is a new generation, so the RTP source follows.
    CHECK(table.touchSession({kAnnaId, "i1"}, makePeer("10.0.0.9", 2000), 7, getTimeAt(0ms))->generation != firstGeneration);
    CHECK(table.touchSession({kAnnaId, "other"}, makePeer("10.0.0.1", 1000), 8, getTimeAt(0ms)) == nullptr);
}

void testExpiryAndOnlineCountRtp() {
    SessionTableV2 table;
    table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms));
    table.registerSession(makeSession(kBenId, "j1", 8, makePeer("10.0.0.2", 1000)), getTimeAt(0ms));
    v2::LastRtpTimeFunction benRtp = [](const std::string& clientId) {
        return clientId == kBenId ? std::optional<SteadyTime>(getTimeAt(290s)) : std::nullopt;
    };
    const SessionV2& anna = *table.findSessionByClientId(kAnnaId);
    CHECK(table.isOnline(anna, getTimeAt(4999ms), 5s, kNoRtp) && !table.isOnline(anna, getTimeAt(5s), 5s, kNoRtp));
    CHECK(table.isOnline(*table.findSessionByClientId(kBenId), getTimeAt(294s), 5s, benRtp));
    CHECK(table.removeExpired(getTimeAt(299s), 300s, benRtp).empty());
    std::vector<SessionV2> expired = table.removeExpired(getTimeAt(300s), 300s, benRtp);
    CHECK(expired.size() == 1 && expired[0].key.clientId == kAnnaId);
    CHECK(table.findSessionByClientId(kBenId) != nullptr);
}

void testKeysRevAndFrameIdsResetOnNewInstance() {
    SessionTableV2 table;
    table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms));
    CHECK(table.getKeysRev(kAnnaId) == 1);
    table.increaseKeysRev(kAnnaId);
    table.storeFrameId(kAnnaId, StateKind::Hear, "Stage", 10);
    table.storeTalkAllFrameId(kAnnaId, 20);
    CHECK(!table.isFrameIdCurrent(kAnnaId, StateKind::Hear, "Stage", 9) && table.isFrameIdCurrent(kAnnaId, StateKind::Hear, "Stage", 10));
    CHECK(!table.isFrameIdCurrent(kAnnaId, StateKind::Talk, "Stage", 19) && table.isFrameIdCurrent(kAnnaId, StateKind::Hear, "FOH", 1));

    // The same instance keeps both after the session ended.
    table.removeSession({kAnnaId, "i1"});
    table.registerSession(makeSession(kAnnaId, "i1", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms));
    CHECK(table.getKeysRev(kAnnaId) == 2 && !table.isFrameIdCurrent(kAnnaId, StateKind::Hear, "Stage", 9));

    table.registerSession(makeSession(kAnnaId, "i2", 7, makePeer("10.0.0.1", 1000)), getTimeAt(0ms));
    CHECK(table.getKeysRev(kAnnaId) == 1 && table.isFrameIdCurrent(kAnnaId, StateKind::Talk, "Stage", 1));
}

} // namespace

int main() {
    testRegisterReplacesAndRefusesSsrcConflict();
    testPeerMovesOnlyOnRisingFrameId();
    testExpiryAndOnlineCountRtp();
    testKeysRevAndFrameIdsResetOnNewInstance();
    std::puts("session_table_v2_test: all passed");
}
