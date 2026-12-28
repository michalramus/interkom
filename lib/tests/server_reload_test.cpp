// ServerReloader: a valid reload reaches the graph and every client as CONF-CHG, an invalid one changes nothing.

#include "check.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "fake_graph.hpp"
#include "fake_link.hpp"
#include "server/ServerCommands.hpp"
#include "server/ServerControlHandler.hpp"
#include "server/ServerCore.hpp"
#include "server/ServerReloader.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

const std::string kAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
const std::string kCleo = "7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f";

std::string makeClientText(const std::string& clientId, const std::string& name) {
    return "client \"" + clientId + "\" { name = \"" + name + "\" }\n";
}

std::string makeGroupText(const std::string& groupId, const std::string& name, const std::vector<std::string>& memberIds) {
    std::string memberList;
    for (const std::string& memberId : memberIds) memberList += (memberList.empty() ? "\"" : ", \"") + memberId + "\"";
    return "group \"" + groupId + "\" {\n  name = \"" + name + "\"\n  members = [" + memberList + "]\n}\n";
}

// Anna and Ben in stage.
const std::string kBaseText = makeClientText(kAnna, "Anna") + makeClientText(kBen, "Ben") +
                              makeGroupText("stage", "Stage", {kAnna, kBen});

const std::string kStateText = "client \"" + kBen + "\" {\n  group \"stage\" {\n    mute = true\n  }\n}\n";

bool hasLine(const std::vector<std::string>& lines, const std::string& part) {
    return std::ranges::any_of(lines, [&](const std::string& line) { return line.find(part) != std::string::npos; });
}

// The server's control side with a config text the test edits; the state DB saves nowhere.
struct Fixture {
    std::string configText = kBaseText;
    ServerSettings settings;
    StateDb stateDb;
    FakeGraph graph;
    FakeLink link;
    control::SteadyTime now = control::SteadyTime{} + 1000s;
    bool hasConfigChanged = false;
    int seenSyncCount = 0;
    std::vector<std::string> logLines;
    control::SessionRegistry registry{300s, [this](const std::string& clientId) { return settings.findClient(clientId) != nullptr; }};
    ServerCore core;
    control::ServerProtocol protocol{link, registry, core, 5004, [this] { return now; }};
    ServerCommands commands{link, registry, settings, stateDb, core, [this] { return now; },
                            [this](const std::string& line) { logLines.push_back(line); }};
    ServerReloader reloader;
    ServerControlHandler handler;

    static ServerSettings loadText(const std::string& text) {
        ServerLoadResult loaded = ServerConfigFile::parse(text, "server.hcl");
        CHECK(loaded.isOk());
        return *loaded.settings;
    }
    static StateDb loadState(const std::string& text) {
        StateLoadResult loaded = StateDb::parse(text, "state.hcl");
        CHECK(loaded.isOk());
        return std::move(*loaded.db);
    }

    Fixture()
        : settings(loadText(kBaseText)), stateDb(loadState(kStateText)),
          core(settings, stateDb, graph,
               ServerCoreOptions{.makeRandomNumber = [n = std::uint32_t{1}]() mutable { return n++; },
                                 .writeLog = [this](const std::string& line) { logLines.push_back(line); }}),
          reloader(settings, stateDb, core, commands, registry, link,
                   ServerReloaderOptions{.loadSettings = [this] { return ServerConfigFile::parse(configText, "server.hcl"); },
                                         .hasConfigChanged = [this] { return std::exchange(hasConfigChanged, false); },
                                         .markConfigSeen = [this] { ++seenSyncCount; },
                                         .writeLog = [this](const std::string& line) { logLines.push_back(line); }}),
          handler(protocol, core, commands, {}, &reloader) {
        stateDb.setSaveFunction([](const hcl::HclDocument&, const std::string&) { return std::optional<hcl::HclError>{}; });
    }

    // Sends one request line on the connection and returns the response line without LF.
    std::string send(control::ConnectionId connectionId, const std::string& line) {
        protocol::DecodeResult decoded = protocol::decode(line);
        CHECK(decoded.isOk());
        std::optional<protocol::Frame> response = handler.onRequest(connectionId, *decoded.frame);
        CHECK(response.has_value());
        std::string responseLine = protocol::encode(*response);
        responseLine.pop_back();
        return responseLine;
    }

    void registerClient(control::ConnectionId connectionId, const std::string& clientId, std::uint32_t ssrc) {
        const std::string response = send(connectionId, "RAPTOR:1:1|REGISTER-1-1-7~type:desktop~clientId:" + clientId +
                                                            "~rtpPort:" + std::to_string(6000 + connectionId) +
                                                            "~ssrc:" + std::to_string(ssrc) +
                                                            "~link:ethernet~appVersion:2.0.0~instance:0123456789abcdef");
        CHECK(response.rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    }

    // The CONF-CHG lines sent since the last call, by connection.
    std::vector<std::pair<control::ConnectionId, std::string>> takeConfChgLines() {
        std::vector<std::pair<control::ConnectionId, std::string>> confChgLines;
        for (std::size_t sentIndex = readCount; sentIndex < link.sentRequests.size(); ++sentIndex) {
            std::string line = protocol::encode(link.sentRequests[sentIndex].request);
            line.pop_back();
            if (line.find("|CONF-CHG-3-1-") != std::string::npos) confChgLines.emplace_back(link.sentRequests[sentIndex].connectionId, line);
        }
        readCount = link.sentRequests.size();
        return confChgLines;
    }
    std::size_t readCount = 0;
};

void testValidReloadSendsConfChgToEverySession() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.registerClient(3, kCleo, 1003); // unknown
    fixture.takeConfChgLines();
    fixture.configText = kBaseText + makeClientText(kCleo, "Cleo");
    fixture.configText.replace(fixture.configText.find("\"Stage\""), 7, "\"Stage 2\"");
    CHECK(!fixture.reloader.reload().has_value());
    const auto confChgLines = fixture.takeConfChgLines();
    CHECK(confChgLines.size() == 3);
    for (const auto& [connectionId, line] : confChgLines) {
        CHECK(line.find("~known:1~name:") != std::string::npos);
    }
    const auto getLineOf = [&](control::ConnectionId connectionId) {
        for (const auto& [lineConnectionId, line] : confChgLines) {
            if (lineConnectionId == connectionId) return line;
        }
        CHECK(false);
        return std::string();
    };
    CHECK(hasLine({getLineOf(1)}, "~groups.stage.name:Stage 2~"));
    CHECK(hasLine({getLineOf(1)}, "~clients:" + kBen + "," + kCleo + "~"));
    CHECK(hasLine({getLineOf(2)}, "~groups.stage.mute:1~")); // Ben's stored state
    CHECK(fixture.settings.findClient(kCleo) != nullptr);
}

void testInvalidReloadKeepsOldAndSendsNothing() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.takeConfChgLines();
    fixture.configText = kBaseText + "grp \"x\" {}\n";
    const auto error = fixture.reloader.reload();
    CHECK(error.has_value() && error->rfind("server.hcl:", 0) == 0);
    CHECK(fixture.takeConfChgLines().empty());
    CHECK(fixture.settings.groups.size() == 1 && fixture.settings.groups[0].name == "Stage");
    const std::string response = fixture.send(1, "RAPTOR:1:6|RELOAD-3-2-0");
    CHECK(response.rfind("RAPTOR:1:6|460~RELOAD-3-2-1~error:server.hcl\\c", 0) == 0);
    CHECK(fixture.takeConfChgLines().empty());
}

void testSemanticallyInvalidReloadIsRejected() {
    Fixture fixture;
    fixture.configText = kBaseText + makeGroupText("foh", "FOH", {kCleo}); // member without client block
    CHECK(fixture.reloader.reload().has_value());
    CHECK(fixture.settings.groups.size() == 1);
}

void testReloadRequestAnswers0AfterSending() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.takeConfChgLines();
    CHECK(fixture.send(1, "RAPTOR:1:6|RELOAD-3-2-0") == "RAPTOR:1:6|0~RELOAD-3-2-0");
    CHECK(fixture.takeConfChgLines().size() == 1);
}

void testReloadWithoutSessionIsAccepted() {
    Fixture fixture;
    CHECK(fixture.send(9, "RAPTOR:1:6|RELOAD-3-2-0") == "RAPTOR:1:6|0~RELOAD-3-2-0");
}

void testReloadFromUnknownClientIs403() {
    Fixture fixture;
    fixture.registerClient(3, kCleo, 1003);
    CHECK(fixture.send(3, "RAPTOR:1:6|RELOAD-3-2-0").rfind("RAPTOR:1:6|403~RELOAD-3-2-", 0) == 0);
    CHECK(fixture.takeConfChgLines().empty());
}

void testJitterChangeRecreatesSource() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(fixture.graph.sources.at(kAnna).jitter.storeChunks == 256);
    fixture.configText = "jitter \"ethernet\" { storeChunks = 300 }\n" + kBaseText;
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.graph.sources.at(kAnna).jitter.storeChunks == 300);
    CHECK(fixture.graph.sources.at(kAnna).ssrc == 1001);
    CHECK(fixture.graph.listeners.contains(kAnna));
    CHECK(!fixture.core.hasPendingChanges());
}

void testDspChangeUpdatesInPlace() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.configText = "dsp {\n input { highpass { enabled = true\n frequencyHz = 100 } }\n"
                         " output { limiter { ceilingDb = -3 } }\n}\n" + kBaseText;
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.graph.sources.at(kAnna).dspUpdateCount == 1);
    CHECK(fixture.graph.sources.at(kAnna).inputDsp.highpass.frequencyHz == 100);
    CHECK(fixture.graph.listeners.at(kAnna).dspUpdateCount == 1);
    CHECK(fixture.graph.listeners.at(kAnna).outputDsp.limiter.ceilingDb == -3);
    CHECK(fixture.reloader.reload() == std::nullopt);
    CHECK(fixture.graph.sources.at(kAnna).dspUpdateCount == 1); // unchanged DSP is not touched again
}

void testRemovedClientBecomesUnknown() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.takeConfChgLines();
    fixture.configText = makeClientText(kAnna, "Anna") + makeGroupText("stage", "Stage", {kAnna});
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(!fixture.graph.sources.contains(kBen) && !fixture.graph.listeners.contains(kBen));
    CHECK(fixture.graph.sources.contains(kAnna));
    CHECK(fixture.stateDb.getClientStates(kBen).empty());
    const auto confChgLines = fixture.takeConfChgLines();
    CHECK(confChgLines.size() == 2);
    for (const auto& [connectionId, line] : confChgLines) {
        if (connectionId != 2) continue;
        CHECK(line.find("~known:0~name:~") != std::string::npos);
        CHECK(line.find("~groups:~clients:") != std::string::npos);
    }
    CHECK(fixture.core.getSessionClientIds() == std::vector<std::string>{kAnna});
}

void testAddedClientBecomesKnown() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(3, kCleo, 1003);
    CHECK(!fixture.graph.sources.contains(kCleo));
    CHECK(fixture.stateDb.getUnknownClients().contains(kCleo));
    fixture.configText = kBaseText + makeClientText(kCleo, "Cleo");
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.graph.sources.contains(kCleo) && fixture.graph.listeners.contains(kCleo));
    CHECK(fixture.graph.sources.at(kCleo).ssrc == 1003);
    CHECK(!fixture.stateDb.getUnknownClients().contains(kCleo));
}

void testGroupMembershipChangeRebuildsRouting() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(fixture.graph.latestRouting->getMix(kBen).size() == 1); // Anna
    fixture.configText = kBaseText.substr(0, kBaseText.find("group")) + makeGroupText("stage", "Stage", {kAnna});
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.graph.latestRouting->getMix(kBen).empty());
    CHECK(fixture.stateDb.getClientStates(kBen).empty()); // Ben left stage
}

void testSendToRemovedClientIsDropped() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(fixture.send(1, "RAPTOR:1:2|SEND-TO-4-1-2~client:" + kBen + "~exclusive:0").rfind("RAPTOR:1:2|0~", 0) == 0);
    CHECK(!fixture.graph.latestRouting->getMix(kBen).empty());
    fixture.configText = makeClientText(kAnna, "Anna") + makeGroupText("stage", "Stage", {kAnna});
    CHECK(!fixture.reloader.reload().has_value());
    // Ben comes back without a group: only a surviving SEND-TO could make him hear Anna.
    fixture.configText = makeClientText(kAnna, "Anna") + makeClientText(kBen, "Ben");
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.graph.sources.contains(kBen));
    CHECK(fixture.graph.latestRouting->getMix(kBen).empty());
}

void testRestartOnlyFieldsKeepOldValues() {
    Fixture fixture;
    fixture.configText = "server { controlPort = 7100\n pingIntervalMs = 500\n }\naudio { sampleRate = 16000 }\n" + kBaseText;
    CHECK(!fixture.reloader.reload().has_value());
    CHECK(fixture.settings.server.controlPort == 7000);
    CHECK(fixture.settings.audio.sampleRate == 12000);
    CHECK(fixture.settings.server.pingIntervalMs == 500);
    CHECK(hasLine(fixture.logLines, "controlPort requires restart"));
    CHECK(hasLine(fixture.logLines, "audio.sampleRate requires restart"));
    CHECK(!hasLine(fixture.logLines, "pingIntervalMs requires restart"));
}

void testRestartOnlyFieldIsValidatedAsWritten() {
    Fixture fixture;
    fixture.configText = "server { sessionTimeoutS = 0 }\n" + kBaseText;
    const auto error = fixture.reloader.reload();
    CHECK(error.has_value() && error->rfind("server.hcl:1: ", 0) == 0);
    const std::string response = fixture.send(1, "RAPTOR:1:6|RELOAD-3-2-0");
    CHECK(response.rfind("RAPTOR:1:6|460~RELOAD-3-2-1~error:server.hcl", 0) == 0);
    CHECK(fixture.settings.groups.size() == 1);
}

void testReloadRequestMarksConfigSeen() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(fixture.send(1, "RAPTOR:1:6|RELOAD-3-2-0") == "RAPTOR:1:6|0~RELOAD-3-2-0");
    CHECK(fixture.seenSyncCount == 1);
}

void testWatcherChangeReloadsAndLogsInvalidOnce() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.takeConfChgLines();
    fixture.configText = kBaseText + "grp \"x\" {}\n";
    fixture.hasConfigChanged = true;
    fixture.handler.onTick();
    fixture.handler.onTick();
    CHECK(std::ranges::count_if(fixture.logLines, [](const std::string& line) { return line.rfind("config: server.hcl:", 0) == 0; }) == 1);
    CHECK(fixture.takeConfChgLines().empty());
    fixture.configText = kBaseText;
    fixture.hasConfigChanged = true;
    fixture.handler.onTick();
    CHECK(fixture.takeConfChgLines().size() == 1);
}

} // namespace

int main() {
    testValidReloadSendsConfChgToEverySession();
    testInvalidReloadKeepsOldAndSendsNothing();
    testSemanticallyInvalidReloadIsRejected();
    testReloadRequestAnswers0AfterSending();
    testReloadWithoutSessionIsAccepted();
    testReloadFromUnknownClientIs403();
    testJitterChangeRecreatesSource();
    testDspChangeUpdatesInPlace();
    testRemovedClientBecomesUnknown();
    testAddedClientBecomesKnown();
    testGroupMembershipChangeRebuildsRouting();
    testSendToRemovedClientIsDropped();
    testRestartOnlyFieldsKeepOldValues();
    testRestartOnlyFieldIsValidatedAsWritten();
    testReloadRequestMarksConfigSeen();
    testWatcherChangeReloadsAndLogsInvalidOnce();
    return 0;
}
