// v2 server core against a fake mix graph: sources, listeners, endpoints, routing, retries and reloads.

#include "check.hpp"
#include "fake_graph.hpp"
#include "server/v2/ServerCoreV2.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace {

const std::string kAnnaId = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBenId = "22222222-2222-4222-8222-222222222222";

const std::string kConfigText = R"(jitter "wifi" {
  storeChunks = 64
}
group "Stage" {}
client "Anna" {
  id = ")" + kAnnaId + R"("
  key "Stage" {}
}
client "Ben" {
  id = ")" + kBenId + R"("
  key "Stage" {}
}
)";

v2::ServerSettings loadSettings(const std::string& configText) {
    v2::ServerLoadResult loaded = v2::ServerConfigFile::parse(configText, "server.hcl");
    if (!loaded.isOk()) std::cerr << *loaded.error << "\n";
    CHECK(loaded.isOk());
    return *loaded.settings;
}

v2::SessionV2 makeSession(const std::string& clientId, const std::string& name, std::uint32_t ssrc, const std::string& ip,
                          std::uint64_t generation) {
    v2::SessionV2 session;
    session.key = {clientId, "i1"};
    session.name = name;
    session.isKnown = !name.empty();
    session.ssrc = ssrc;
    session.peer = asio::ip::udp::endpoint(asio::ip::make_address(ip), 40000);
    session.link = "wifi";
    session.generation = generation;
    return session;
}

Routing makeRouting(const std::map<std::string, std::vector<MixSource>>& mixesByListener) {
    return Routing(mixesByListener);
}

struct Fixture {
    v2::ServerSettings settings = loadSettings(kConfigText);
    FakeGraph graph;
    std::vector<std::string> logLines;
    std::uint32_t nextRandomNumber = 0;
    std::vector<std::uint32_t> randomNumbers;
    v2::ServerCoreV2 core{settings, graph,
                          v2::ServerCoreV2Options{.makeRandomNumber =
                                                      [this] {
                                                          if (nextRandomNumber < randomNumbers.size()) return randomNumbers[nextRandomNumber++];
                                                          return 1000 + nextRandomNumber++;
                                                      },
                                                  .writeLog = [this](const std::string& line) { logLines.push_back(line); }}};

    std::size_t countLogLines(const std::string& text) const {
        return static_cast<std::size_t>(
            std::ranges::count_if(logLines, [&](const std::string& line) { return line.find(text) != std::string::npos; }));
    }
};

void testKnownSessionGetsSourceAndListener() {
    Fixture fixture;
    fixture.randomNumbers = {0, 7, 9};
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1),
                                makeSession("33333333-3333-4333-8333-333333333333", "", 8, "10.0.0.3", 2)},
                               makeRouting({}));
    CHECK(fixture.graph.sources.size() == 1);
    const FakeGraph::SourceRecord& source = fixture.graph.sources.at(kAnnaId);
    CHECK(source.ssrc == 7);
    CHECK(formatEndpoint(source.peerAddress).starts_with("10.0.0.1:"));
    CHECK(source.jitter.storeChunks == 64);
    CHECK(fixture.graph.listeners.size() == 1);
    // Zero and the client's own SSRC are skipped.
    CHECK(fixture.graph.listeners.at(kAnnaId).serverSsrc == 9);
    CHECK(!fixture.graph.listeners.at(kAnnaId).endpoint.has_value());
    CHECK(fixture.core.getSessionClientIds() == std::vector<std::string>{kAnnaId});
}

void testFixedPortListenerUsesPeerIp() {
    Fixture fixture;
    v2::SessionV2 session = makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1);
    session.rtpPort = 6000;
    fixture.core.applySessions({session}, makeRouting({}));
    CHECK(formatEndpoint(*fixture.graph.listeners.at(kAnnaId).endpoint) == "10.0.0.1:6000");
    // A fixed port never learns from RTP.
    fixture.graph.sources.at(kAnnaId).latestEndpoint = resolveEndpoint("10.0.0.1", 7000);
    fixture.core.onTick();
    CHECK(formatEndpoint(*fixture.graph.listeners.at(kAnnaId).endpoint) == "10.0.0.1:6000");
}

void testLearnedPortFollowsRtp() {
    Fixture fixture;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)}, makeRouting({}));
    fixture.core.onTick();
    CHECK(!fixture.graph.listeners.at(kAnnaId).endpoint.has_value());
    fixture.graph.sources.at(kAnnaId).latestEndpoint = resolveEndpoint("10.0.0.1", 7000);
    fixture.core.onTick();
    CHECK(formatEndpoint(*fixture.graph.listeners.at(kAnnaId).endpoint) == "10.0.0.1:7000");
    CHECK(formatEndpoint(*fixture.core.getListenerEndpoint(kAnnaId)) == "10.0.0.1:7000");
    fixture.graph.sources.at(kAnnaId).latestEndpoint = resolveEndpoint("10.0.0.1", 7001);
    fixture.core.onTick();
    fixture.core.onTick();
    CHECK(formatEndpoint(*fixture.graph.listeners.at(kAnnaId).endpoint) == "10.0.0.1:7001");
    CHECK(fixture.graph.listeners.at(kAnnaId).endpointChangeCount == 2);
}

void testRejectedSourceIsLoggedOnce() {
    Fixture fixture;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)}, makeRouting({}));
    fixture.graph.sources.at(kAnnaId).rejectedEndpoint = resolveEndpoint("10.9.9.9", 7000);
    fixture.core.onTick();
    fixture.core.onTick();
    CHECK(fixture.countLogLines("RTP from 10.9.9.9:7000 rejected, expected 10.0.0.1") == 1);
}

void testRoutingIsAppliedOnlyWhenChanged() {
    Fixture fixture;
    std::vector<v2::SessionV2> sessions{makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1), makeSession(kBenId, "Ben", 8, "10.0.0.2", 2)};
    Routing routing = makeRouting({{kAnnaId, {{kBenId, 128}}}, {kBenId, {{kAnnaId, 32}}}});
    fixture.core.applySessions(sessions, routing);
    CHECK(fixture.graph.latestRouting->getMix(kBenId) == (std::vector<MixSource>{{kAnnaId, 32}}));
    fixture.graph.latestRouting.reset();
    fixture.core.applySessions(sessions, routing);
    fixture.core.onTick();
    CHECK(!fixture.graph.latestRouting.has_value());
    fixture.core.applySessions(sessions, makeRouting({}));
    CHECK(fixture.graph.latestRouting->isSilent(kBenId));
}

void testEndedSessionLosesSourceAndListener() {
    Fixture fixture;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)}, makeRouting({}));
    fixture.core.applySessions({}, makeRouting({}));
    CHECK(fixture.graph.sources.empty());
    CHECK(fixture.graph.listeners.empty());
    CHECK(fixture.core.getSessionClientIds().empty());
}

void testNewGenerationRecreatesSourceOnNewIp() {
    Fixture fixture;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)}, makeRouting({}));
    fixture.graph.sources.at(kAnnaId).latestEndpoint = resolveEndpoint("10.0.0.1", 7000);
    fixture.core.onTick();
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.5", 2)}, makeRouting({}));
    CHECK(formatEndpoint(fixture.graph.sources.at(kAnnaId).peerAddress).starts_with("10.0.0.5:"));
    // A learned port on another IP is dropped until the next accepted packet.
    CHECK(!fixture.graph.listeners.at(kAnnaId).endpoint.has_value());
    CHECK(!fixture.core.getListenerEndpoint(kAnnaId).has_value());
}

void testNewGenerationWaitsForOldSourceRemoval() {
    Fixture fixture;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)}, makeRouting({}));
    fixture.graph.refusedCallCount = 1;
    fixture.core.applySessions({makeSession(kAnnaId, "Anna", 7, "10.0.0.5", 2)}, makeRouting({}));
    CHECK(fixture.core.hasPendingChanges());
    fixture.graph.refusedCallCount = 1;
    fixture.core.onTick();
    CHECK(fixture.core.hasPendingChanges());
    fixture.core.onTick();
    CHECK(!fixture.core.hasPendingChanges());
    CHECK(formatEndpoint(fixture.graph.sources.at(kAnnaId).peerAddress).starts_with("10.0.0.5:"));
    CHECK(fixture.countLogLines("cannot add source") == 0);
    CHECK(fixture.countLogLines("cannot remove old source") == 1);
}

void testRefusedChangesAreRetriedAndLoggedOnce() {
    Fixture fixture;
    fixture.graph.refusedCallCount = 4;
    std::vector<v2::SessionV2> sessions{makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)};
    fixture.core.applySessions(sessions, makeRouting({{kAnnaId, {}}}));
    CHECK(fixture.core.hasPendingChanges());
    fixture.core.onTick();
    CHECK(fixture.core.hasPendingChanges());
    fixture.core.onTick();
    CHECK(!fixture.core.hasPendingChanges());
    CHECK(fixture.graph.sources.contains(kAnnaId));
    CHECK(fixture.graph.listeners.contains(kAnnaId));
    CHECK(fixture.graph.latestRouting.has_value());
    CHECK(fixture.countLogLines("cannot add source") == 1);
}

void testReloadReappliesDspAndJitter() {
    Fixture fixture;
    std::vector<v2::SessionV2> sessions{makeSession(kAnnaId, "Anna", 7, "10.0.0.1", 1)};
    fixture.core.applySessions(sessions, makeRouting({}));
    InputDspConfig changedInputDsp = fixture.settings.dsp.input;
    changedInputDsp.compressor.thresholdDb += 3;
    fixture.settings.dsp.input = changedInputDsp;
    fixture.settings.dsp.output.limiter.ceilingDb -= 1;
    fixture.core.applySessions(sessions, makeRouting({}));
    CHECK(fixture.graph.sources.at(kAnnaId).dspUpdateCount == 1);
    CHECK(fixture.graph.sources.at(kAnnaId).inputDsp == changedInputDsp);
    CHECK(fixture.graph.listeners.at(kAnnaId).dspUpdateCount == 1);
    CHECK(fixture.graph.listeners.at(kAnnaId).outputDsp == fixture.settings.dsp.output);
    fixture.settings.jitterProfiles["wifi"].storeChunks = 32;
    fixture.core.applySessions(sessions, makeRouting({}));
    CHECK(fixture.graph.sources.at(kAnnaId).jitter.storeChunks == 32);
}

} // namespace

int main() {
    testKnownSessionGetsSourceAndListener();
    testFixedPortListenerUsesPeerIp();
    testLearnedPortFollowsRtp();
    testRejectedSourceIsLoggedOnce();
    testRoutingIsAppliedOnlyWhenChanged();
    testEndedSessionLosesSourceAndListener();
    testNewGenerationRecreatesSourceOnNewIp();
    testNewGenerationWaitsForOldSourceRemoval();
    testRefusedChangesAreRetriedAndLoggedOnce();
    testReloadReappliesDspAndJitter();
    std::cout << "server_core_v2_test ok\n";
    return 0;
}
