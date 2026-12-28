// Client protocol core against a scripted fake server on loopback TCP.

#include "check.hpp"
#include "client/ClientEffectiveConfig.hpp"

#include <iostream>
#include <string>

namespace {

const std::string kAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";

const std::string kRegisterResponseLine =
    "RAPTOR:1:1|0~REGISTER-1-1-18~serverRtpPort:5004~versions:1~known:1~name:Anna~audio.sampleRate:48000~"
    "audio.framesPerChunk:96~ping.intervalMs:40~jitter.depthLevelsChunks:3,6~jitter.storeChunks:128~"
    "groups:stage,foh~groups.stage.name:Stage\\c left~groups.stage.mute:0~groups.stage.deaf:1~"
    "groups.stage.volume:90~groups.foh.name:FOH~groups.foh.mute:1~clients:" +
    kBen + "~clients." + kBen + ".name:Ben";

void testParseClientConfig() {
    const protocol::DecodeResult decoded = protocol::decode(kRegisterResponseLine);
    CHECK(decoded.isOk());
    const ClientEffectiveConfig config = parseClientConfig(*decoded.frame);
    CHECK(config.isKnown);
    CHECK(config.name == "Anna");
    CHECK(config.audio.sampleRate == 48000);
    CHECK(config.audio.framesPerChunk == 96);
    CHECK(config.pingIntervalMs == 40);
    CHECK((config.jitter.depthLevelsChunks == std::vector<std::uint32_t>{3, 6}));
    CHECK(config.jitter.storeChunks == 128);
    CHECK(config.jitter.inboxChunks == JitterConfig{}.inboxChunks);
    CHECK(config.groups.size() == 2);
    CHECK((config.groups[0] == ClientGroupState{"stage", "Stage: left", false, true, 90}));
    CHECK((config.groups[1] == ClientGroupState{"foh", "FOH", true, false, 100}));
    CHECK((config.clients == std::vector<ClientPeer>{{kBen, "Ben"}}));
}

} // namespace

int main() {
    testParseClientConfig();
    std::cout << "client_session_test ok\n";
    return 0;
}
