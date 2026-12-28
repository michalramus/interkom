// Who-hears-whom matrix: mute, deaf, volume, multi-group dedupe, SEND-TO.

#include "check.hpp"
#include "mix/Routing.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

RoutingClient makeClient(std::string clientId, std::vector<std::string> groupIds,
                         std::map<std::string, GroupState> groupStates = {}) {
    return {std::move(clientId), std::move(groupIds), std::move(groupStates)};
}

const std::uint8_t kUnity = 128;

void groupMembersHearEachOtherButNotThemselves() {
    Routing routing({makeClient("a", {"stage"}), makeClient("b", {"stage"}), makeClient("c", {"stage"})}, {});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}, {"c", kUnity}}));
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", kUnity}, {"b", kUnity}}));
    CHECK(!routing.isSilent("a"));
}

void volumeMapsToWeightWithUnityAt100() {
    CHECK(getWeightFromVolume(0) == 0);
    CHECK(getWeightFromVolume(50) == 64);
    CHECK(getWeightFromVolume(100) == 128);
    CHECK(getWeightFromVolume(150) == 192);
    CHECK(getWeightFromVolume(199) == 255);
    CHECK(getWeightFromVolume(200) == 255);
    CHECK(getWeightFromVolume(-5) == 0);
}

void mutedMemberIsNotHeardInThatGroup() {
    Routing routing({makeClient("a", {"stage", "foh"}, {{"stage", {.mute = true}}}), makeClient("b", {"stage"}),
                     makeClient("c", {"foh"})},
                    {});
    CHECK(routing.getMix("b").empty());
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", kUnity}}));
    CHECK(routing.isSilent("b"));
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}, {"c", kUnity}}));
}

void deafListenerDoesNotHearThatGroup() {
    Routing routing({makeClient("a", {"stage", "foh"}, {{"stage", {.deaf = true}}}), makeClient("b", {"stage"}),
                     makeClient("c", {"foh"})},
                    {});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"c", kUnity}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", kUnity}}));
}

void deafInAllGroupsHearsNothing() {
    Routing routing({makeClient("a", {"stage", "foh"}, {{"stage", {.deaf = true}}, {"foh", {.deaf = true}}}),
                     makeClient("b", {"stage", "foh"})},
                    {});
    CHECK(routing.isSilent("a"));
    CHECK(!routing.isSilent("b"));
}

void listenerVolumeSetsWeightPerGroup() {
    Routing routing({makeClient("a", {"stage", "foh"}, {{"stage", {.volume = 50}}, {"foh", {.volume = 150}}}),
                     makeClient("b", {"stage"}), makeClient("c", {"foh"})},
                    {});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", 64}, {"c", 192}}));
}

void sourceInSeveralGroupsIsHeardOnceAtMaxVolume() {
    Routing routing({makeClient("a", {"stage", "foh"}, {{"stage", {.volume = 50}}, {"foh", {.volume = 150}}}),
                     makeClient("b", {"stage", "foh"})},
                    {});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", 192}}));
}

void zeroVolumeDropsTheSource() {
    Routing routing({makeClient("a", {"stage"}, {{"stage", {.volume = 0}}}), makeClient("b", {"stage"})}, {});
    CHECK(routing.isSilent("a"));
    CHECK(!routing.needsRtpFrom("b"));
    CHECK(routing.needsRtpFrom("a"));
}

void clientWithoutGroupsHearsNothing() {
    Routing routing({makeClient("stranger", {}), makeClient("a", {"stage"}), makeClient("b", {"stage"})}, {});
    CHECK(routing.isSilent("stranger"));
    CHECK(routing.isSilent("nobody"));
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}}));
}

void sendToClientAddsSenderToTargetMix() {
    Routing routing({makeClient("a", {"stage"}), makeClient("b", {"stage"}), makeClient("c", {"foh"})},
                    {{.senderId = "a", .targetClientId = "c"}});
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", kUnity}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", kUnity}}));
}

void sendToIsHeardFromMutedSender() {
    Routing routing({makeClient("a", {"stage"}, {{"stage", {.mute = true}}}), makeClient("b", {"stage"}),
                     makeClient("c", {"foh"})},
                    {{.senderId = "a", .targetClientId = "c"}});
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", kUnity}}));
    CHECK(routing.isSilent("b"));
}

void sendToIsHeardByDeafTarget() {
    Routing routing({makeClient("a", {"stage"}), makeClient("c", {"foh"}, {{"foh", {.deaf = true}}})},
                    {{.senderId = "a", .targetClientId = "c"}});
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", kUnity}}));
}

void sendToGroupReachesMembersAtTheirGroupVolume() {
    Routing routing({makeClient("a", {"stage"}), makeClient("b", {"stage"}),
                     makeClient("c", {"foh"}, {{"foh", {.volume = 50}}}),
                     makeClient("d", {"foh"}, {{"foh", {.deaf = true}}})},
                    {{.senderId = "a", .targetGroupId = "foh"}});
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"a", 64}, {"d", 64}}));
    CHECK((routing.getMix("d") == std::vector<MixSource>{{"a", kUnity}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", kUnity}}));
}

void exclusiveSendToRemovesSenderFromGroupMixes() {
    std::vector<RoutingClient> clients{makeClient("a", {"stage", "foh"}), makeClient("b", {"stage"}),
                                       makeClient("c", {"foh"})};
    Routing exclusiveRouting(clients, {{.senderId = "a", .targetClientId = "c", .isExclusive = true}});
    CHECK(exclusiveRouting.isSilent("b"));
    CHECK((exclusiveRouting.getMix("c") == std::vector<MixSource>{{"a", kUnity}}));
    CHECK((exclusiveRouting.getMix("a") == std::vector<MixSource>{{"b", kUnity}, {"c", kUnity}}));

    Routing sharedRouting(clients, {{.senderId = "a", .targetClientId = "c", .isExclusive = false}});
    CHECK((sharedRouting.getMix("b") == std::vector<MixSource>{{"a", kUnity}}));
}

void senderNeverHearsItselfThroughSendTo() {
    Routing routing({makeClient("a", {"stage"}), makeClient("b", {"stage"})},
                    {{.senderId = "a", .targetGroupId = "stage"}, {.senderId = "b", .targetClientId = "b"}});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", kUnity}}));
}

void sendToFromOrToUnknownClientIsIgnored() {
    Routing routing({makeClient("a", {"stage"}), makeClient("b", {"stage"})},
                    {{.senderId = "ghost", .targetClientId = "a"}, {.senderId = "b", .targetClientId = "ghost"}});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}}));
    CHECK(routing.isSilent("ghost"));
}

} // namespace

int main() {
    groupMembersHearEachOtherButNotThemselves();
    volumeMapsToWeightWithUnityAt100();
    mutedMemberIsNotHeardInThatGroup();
    deafListenerDoesNotHearThatGroup();
    deafInAllGroupsHearsNothing();
    listenerVolumeSetsWeightPerGroup();
    sourceInSeveralGroupsIsHeardOnceAtMaxVolume();
    zeroVolumeDropsTheSource();
    clientWithoutGroupsHearsNothing();
    sendToClientAddsSenderToTargetMix();
    sendToIsHeardFromMutedSender();
    sendToIsHeardByDeafTarget();
    sendToGroupReachesMembersAtTheirGroupVolume();
    exclusiveSendToRemovesSenderFromGroupMixes();
    senderNeverHearsItselfThroughSendTo();
    sendToFromOrToUnknownClientIsIgnored();
    std::cout << "routing: ok\n";
    return 0;
}
