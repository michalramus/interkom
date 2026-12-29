// v2 mix rules: group hear/talk, direct talk, client key gating, max volume, dim and TALKERS.

#include "check.hpp"
#include "server/v2/RoutingV2.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using v2::ClientKey;
using v2::RoutingClientV2;
using v2::RoutingV2;
using v2::TalkerRecord;
using v2::TargetKind;

const std::uint8_t kUnity = 128;
const double kDimDb = -12;
const std::uint8_t kDimmedUnity = 32; // 128 lowered by 12 dB

ClientKey makeGroupKey(std::string target, bool isHearing, bool isTalking, int volume = 100) {
    return {.target = std::move(target), .kind = TargetKind::Group, .hear = isHearing, .talk = isTalking, .volume = volume};
}

ClientKey makeClientKey(std::string target, bool isHearing, bool isTalking, int volume = 100) {
    return {.target = std::move(target), .kind = TargetKind::Client, .hear = isHearing, .talk = isTalking, .volume = volume};
}

RoutingClientV2 makeClient(std::string name, std::vector<ClientKey> keys, bool isOnline = true) {
    return {.clientId = "id-" + name, .name = std::move(name), .isOnline = isOnline, .keys = std::move(keys)};
}

void testGroupTalkIsHeardByGroupHearers() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}),
                       makeClient("Ben", {makeGroupKey("Stage", true, false)}),
                       makeClient("Cleo", {makeGroupKey("Stage", false, true)})},
                      kDimDb);
    CHECK((routing.getMix("Anna") == std::vector<MixSource>{{"id-Cleo", kUnity}}));
    CHECK((routing.getMix("Ben") == std::vector<MixSource>{{"id-Cleo", kUnity}}));
    CHECK(routing.getMix("Cleo").empty());
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Cleo", false, "Stage"}}));
    CHECK(routing.getTalkers("Cleo").empty());
}

void testHearOffOrNoKeyHearsNoGroupTalk() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", false, false)}), makeClient("Ben", {}),
                       makeClient("Cleo", {makeGroupKey("Stage", true, true)})},
                      kDimDb);
    CHECK(routing.getMix("Anna").empty());
    CHECK(routing.getMix("Ben").empty());
}

void testTalkerNeverHearsItself() {
    RoutingV2 routing({makeClient("Cleo", {makeGroupKey("Stage", true, true)})}, kDimDb);
    CHECK(routing.getMix("Cleo").empty());
    CHECK(routing.getTalkers("Cleo").empty());
}

void testDirectTalkIsHeardWithoutKey() {
    RoutingV2 routing({makeClient("Anna", {}), makeClient("Ben", {makeClientKey("Anna", true, true)}), makeClient("Cleo", {})},
                      kDimDb);
    CHECK((routing.getMix("Anna") == std::vector<MixSource>{{"id-Ben", kUnity}}));
    CHECK(routing.getMix("Cleo").empty());
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Ben", true, ""}}));
}

void testClientKeyHearOffBlocksDirectTalkOnly() {
    RoutingV2 routing({makeClient("Anna", {makeClientKey("Ben", false, false), makeGroupKey("Stage", true, false)}),
                       makeClient("Ben", {makeClientKey("Anna", true, true), makeGroupKey("Stage", true, false)})},
                      kDimDb);
    CHECK(routing.getMix("Anna").empty());
    CHECK(routing.getTalkers("Anna").empty());
    CHECK(!routing.isDimmed("Anna"));

    // A client key's hear does not make the listener hear the client's group talk either way.
    RoutingV2 groupRouting({makeClient("Anna", {makeClientKey("Ben", false, false), makeGroupKey("Stage", true, false)}),
                            makeClient("Ben", {makeGroupKey("Stage", true, true)})},
                           kDimDb);
    CHECK((groupRouting.getMix("Anna") == std::vector<MixSource>{{"id-Ben", kUnity}}));
    RoutingV2 hearKeyRouting({makeClient("Anna", {makeClientKey("Ben", true, false)}),
                              makeClient("Ben", {makeGroupKey("Stage", true, true)})},
                             kDimDb);
    CHECK(hearKeyRouting.getMix("Anna").empty());
}

void testHighestVolumeOverPathsWins() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false, 50), makeGroupKey("FOH", true, false, 150)}),
                       makeClient("Cleo", {makeGroupKey("Stage", false, true), makeGroupKey("FOH", false, true)})},
                      kDimDb);
    CHECK((routing.getMix("Anna") == std::vector<MixSource>{{"id-Cleo", 192}}));
    // The group is the first in the listener's key order.
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Cleo", false, "Stage"}}));

    RoutingV2 directRouting({makeClient("Anna", {makeGroupKey("Stage", true, false, 150), makeClientKey("Ben", true, false, 50)}),
                             makeClient("Ben", {makeGroupKey("Stage", false, true), makeClientKey("Anna", true, true)})},
                            kDimDb);
    CHECK((directRouting.getMix("Anna") == std::vector<MixSource>{{"id-Ben", 192}}));
    CHECK((directRouting.getTalkers("Anna") == std::vector<TalkerRecord>{{"Ben", true, ""}}));
}

void testDirectTalkDimsOtherSources() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}),
                       makeClient("Ben", {makeClientKey("Anna", true, true)}),
                       makeClient("Cleo", {makeGroupKey("Stage", false, true)})},
                      kDimDb);
    CHECK(routing.isDimmed("Anna"));
    CHECK((routing.getMix("Anna") == std::vector<MixSource>{{"id-Ben", kUnity}, {"id-Cleo", kDimmedUnity}}));
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Ben", true, ""}, {"Cleo", false, "Stage"}}));
}

void testOfflineDirectTalkerNeitherDimsNorShows() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}),
                       makeClient("Ben", {makeClientKey("Anna", true, true)}, false),
                       makeClient("Cleo", {makeGroupKey("Stage", false, true)}, false)},
                      kDimDb);
    CHECK(!routing.isDimmed("Anna"));
    CHECK((routing.getMix("Anna") == std::vector<MixSource>{{"id-Ben", kUnity}, {"id-Cleo", kUnity}}));
    // A group talker with a session shows even while offline.
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Cleo", false, "Stage"}}));
}

void testOfflineDirectAndGroupTalkerShowsByGroup() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}),
                       makeClient("Ben", {makeClientKey("Anna", true, true), makeGroupKey("Stage", false, true)}, false)},
                      kDimDb);
    CHECK(!routing.isDimmed("Anna"));
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{{"Ben", false, "Stage"}}));
}

void testTalkersOrderDirectFirstThenByName() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}),
                       makeClient("Zoe", {makeClientKey("Anna", true, true)}),
                       makeClient("Dan", {makeClientKey("Anna", true, true)}),
                       makeClient("Cleo", {makeGroupKey("Stage", false, true)}),
                       makeClient("Ben", {makeGroupKey("Stage", false, true)})},
                      kDimDb);
    CHECK((routing.getTalkers("Anna") == std::vector<TalkerRecord>{
                                             {"Dan", true, ""}, {"Zoe", true, ""}, {"Ben", false, "Stage"}, {"Cleo", false, "Stage"}}));
}

void testRoutingIsKeyedByClientId() {
    RoutingV2 routing({makeClient("Anna", {makeGroupKey("Stage", true, false)}), makeClient("Cleo", {makeGroupKey("Stage", false, true)})},
                      kDimDb);
    Routing graphRouting = routing.getRouting();
    CHECK((graphRouting.getMix("id-Anna") == std::vector<MixSource>{{"id-Cleo", kUnity}}));
    CHECK(graphRouting.isSilent("id-Cleo"));
}

} // namespace

int main() {
    testGroupTalkIsHeardByGroupHearers();
    testHearOffOrNoKeyHearsNoGroupTalk();
    testTalkerNeverHearsItself();
    testDirectTalkIsHeardWithoutKey();
    testClientKeyHearOffBlocksDirectTalkOnly();
    testHighestVolumeOverPathsWins();
    testDirectTalkDimsOtherSources();
    testOfflineDirectTalkerNeitherDimsNorShows();
    testOfflineDirectAndGroupTalkerShowsByGroup();
    testTalkersOrderDirectFirstThenByName();
    testRoutingIsKeyedByClientId();
    std::puts("routing_v2_test: all passed");
}
