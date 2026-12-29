// isMediaMuted: group mutes and the SEND-TO override.

#include "check.hpp"
#include "client/MediaMuteRule.hpp"

namespace {

ClientGroupState makeGroup(bool isMuted) {
    ClientGroupState group;
    group.id = "g";
    group.isMuted = isMuted;
    return group;
}

SendToStatus makeSendTo(bool isPending, std::optional<std::uint32_t> errorCode) {
    SendToStatus status;
    status.target = SendToTarget{.clientId = "c"};
    status.isPending = isPending;
    status.errorCode = errorCode;
    return status;
}

void mutesOnlyWhenEveryGroupIsMuted() {
    CHECK(isMediaMuted({makeGroup(true), makeGroup(true)}, {}));
    CHECK(!isMediaMuted({makeGroup(true), makeGroup(false)}, {}));
    CHECK(!isMediaMuted({makeGroup(false)}, {}));
}

void mutesWithoutGroups() {
    CHECK(isMediaMuted({}, {}));
}

void sendToOverridesMute() {
    CHECK(!isMediaMuted({makeGroup(true)}, makeSendTo(false, std::nullopt)));
    CHECK(!isMediaMuted({makeGroup(true)}, makeSendTo(true, std::nullopt)));
    CHECK(!isMediaMuted({}, makeSendTo(false, std::nullopt)));
}

void refusedOrStoppingSendToDoesNotOverride() {
    CHECK(isMediaMuted({makeGroup(true)}, makeSendTo(false, 409)));
    SendToStatus stopping;
    stopping.isPending = true;
    CHECK(isMediaMuted({makeGroup(true)}, stopping));
}

} // namespace

int main() {
    mutesOnlyWhenEveryGroupIsMuted();
    mutesWithoutGroups();
    sendToOverridesMute();
    refusedOrStoppingSendToDoesNotOverride();
    return 0;
}
