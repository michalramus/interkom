// ServerCommands: mute/deaf ordered by client frame id, server-sent state, SEND-TO, ALARM, volume and gain.

#include "check.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "fake_graph.hpp"
#include "server/ServerCommands.hpp"
#include "server/ServerControlHandler.hpp"
#include "server/ServerCore.hpp"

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
const std::string kStranger = "0e9d8c7b-6a5f-4e3d-8c2b-1a0f9e8d7c6b";

// Anna is in stage and foh, Ben in stage, Cleo in foh.
const std::string kServerText = "client \"" + kAnna + "\" { name = \"Anna\" }\n" +
                                "client \"" + kBen + "\" { name = \"Ben\" }\n" +
                                "client \"" + kCleo + "\" { name = \"Cleo\" }\n" +
                                "group \"stage\" {\n  name = \"Stage\"\n  members = [\"" + kAnna + "\", \"" + kBen +
                                "\"]\n}\n" +
                                "group \"foh\" {\n  name = \"FOH\"\n  members = [\"" + kAnna + "\", \"" + kCleo +
                                "\"]\n}\n";

// Anna starts muted in foh.
const std::string kStateText = "client \"" + kAnna + "\" {\n  group \"foh\" {\n    mute = true\n  }\n}\n";

// Records the requests the server sends; their callbacks are answered by the test.
struct FakeLink : control::ControlLink {
    struct SentRequest {
        control::ConnectionId connectionId = 0;
        protocol::Frame request;
        control::ResponseCallback onResponse;
    };

    std::vector<SentRequest> sentRequests;
    std::size_t readCount = 0;
    std::uint32_t nextFrameId = 1;

    // The requests sent since the last call, as lines without LF.
    std::vector<std::string> takeNewLines() {
        std::vector<std::string> newLines;
        for (; readCount < sentRequests.size(); ++readCount) {
            std::string line = protocol::encode(sentRequests[readCount].request);
            line.pop_back();
            newLines.push_back(std::move(line));
        }
        return newLines;
    }
    // Answers a sent request with a code, or with nothing as a timeout does.
    void answer(std::size_t requestIndex, std::optional<std::uint32_t> responseCode) {
        SentRequest& sentRequest = sentRequests.at(requestIndex);
        if (!responseCode) {
            sentRequest.onResponse(std::nullopt);
            return;
        }
        sentRequest.onResponse(protocol::makeResponse(sentRequest.request, *responseCode));
    }

    void sendRequest(control::ConnectionId connectionId, protocol::Frame request, control::ResponseCallback onResponse) override {
        request.frameId = nextFrameId++;
        sentRequests.push_back({connectionId, std::move(request), std::move(onResponse)});
    }
    void closeConnection(control::ConnectionId) override {}
    std::string getPeerAddress(control::ConnectionId) const override { return "127.0.0.1"; }
};

ServerSettings loadSettings() {
    ServerLoadResult loaded = ServerConfigFile::parse(kServerText, "server.hcl");
    CHECK(loaded.isOk());
    return *loaded.settings;
}

StateDb loadState() {
    StateLoadResult loaded = StateDb::parse(kStateText, "state.hcl");
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

// The server's control side with fake I/O; the state DB saves nowhere.
struct Fixture {
    ServerSettings settings = loadSettings();
    StateDb stateDb = loadState();
    FakeGraph graph;
    FakeLink link;
    control::SteadyTime now = control::SteadyTime{} + 1000s;
    bool isSaveFailing = false;
    bool isSaveReplacingFile = false;
    std::vector<std::string> logLines;
    std::uint32_t nextRandomNumber = 1;
    control::SessionRegistry registry{300s, [this](const std::string& clientId) { return settings.findClient(clientId) != nullptr; }};
    ServerCore core{settings, stateDb, graph,
                    ServerCoreOptions{.makeRandomNumber = [this] { return nextRandomNumber++; },
                                      .writeLog = [this](const std::string& line) { logLines.push_back(line); }}};
    control::ServerProtocol protocol{link, registry, core, 5004, [this] { return now; }};
    ServerCommands commands{link, registry, settings, stateDb, core, [this] { return now; },
                            [this](const std::string& line) { logLines.push_back(line); }};
    ServerControlHandler handler{protocol, core, commands};

    Fixture() {
        stateDb.setSaveFunction([this](const hcl::HclDocument&, const std::string&) -> std::optional<hcl::HclError> {
            if (isSaveReplacingFile) return hcl::HclError{hcl::HclError::Kind::Io, "sync failed", 0, true};
            if (isSaveFailing) return hcl::HclError{hcl::HclError::Kind::Io, "disk full", 0, false};
            return std::nullopt;
        });
    }

    // Sends one request line on the connection and returns the response line without LF.
    std::string send(control::ConnectionId connectionId, const std::string& line) {
        protocol::DecodeResult decoded = protocol::decode(line);
        if (!decoded.isOk()) std::cerr << "bad test line: " << line << "\n";
        CHECK(decoded.isOk());
        std::optional<protocol::Frame> response = handler.onRequest(connectionId, *decoded.frame);
        CHECK(response.has_value());
        std::string responseLine = protocol::encode(*response);
        responseLine.pop_back();
        return responseLine;
    }

    void registerClient(control::ConnectionId connectionId, const std::string& clientId, std::uint32_t ssrc,
                        const std::string& instance = "0123456789abcdef") {
        const std::string response = send(connectionId, "RAPTOR:1:1|REGISTER-1-1-7~type:desktop~clientId:" + clientId +
                                                            "~rtpPort:" + std::to_string(6000 + connectionId) +
                                                            "~ssrc:" + std::to_string(ssrc) +
                                                            "~link:ethernet~appVersion:2.0.0~instance:" + instance);
        CHECK(response.rfind("RAPTOR:1:1|0~REGISTER-1-1-", 0) == 0);
    }

    void tickAfter(control::SteadyTime::duration elapsed) {
        now += elapsed;
        handler.onTick();
    }

    std::vector<std::string> getMixIds(const std::string& listenerId) const {
        std::vector<std::string> mixIds;
        for (const MixSource& mixSource : graph.latestRouting->getMix(listenerId)) mixIds.push_back(mixSource.clientId);
        return mixIds;
    }
};

bool expectLine(const std::string& actualLine, const std::string& expectedLine) {
    if (actualLine != expectedLine) std::cerr << "got      " << actualLine << "\nexpected " << expectedLine << "\n";
    return actualLine == expectedLine;
}

void testMuteGroupAnswersFullState() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage"),
                     "RAPTOR:1:3|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1"));
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
}

void testUnmuteWithoutGroupCoversAllGroups() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:4|UNMUTE-2-6-0"),
                     "RAPTOR:1:4|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:0"));
    CHECK(!fixture.stateDb.getGroupState(kAnna, "foh").mute);
}

void testDeafAnswersDeafState() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:7|DEAF-2-7-1~group:foh"),
                     "RAPTOR:1:7|0~DEAF-2-7-3~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:1"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:8|UNDEAF-2-8-0"),
                     "RAPTOR:1:8|0~UNDEAF-2-8-3~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:0"));
    CHECK(fixture.stateDb.getGroupState(kAnna, "foh").mute); // mute untouched
}

void testUnknownOrForeignGroupIs404ForWholeCommand() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:8|UNDEAF-2-8-1~group:monitors"),
                     "RAPTOR:1:8|404~UNDEAF-2-8-4~error:unknown group~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:0"));
    CHECK(expectLine(fixture.send(2, "RAPTOR:1:9|MUTE-2-5-1~group:foh"),
                     "RAPTOR:1:9|404~MUTE-2-5-3~error:not a member of the group~groups:stage~groups.stage.mute:0"));
    CHECK(fixture.stateDb.getClientStates(kBen).empty());
    // The 404 stored no frame id, so an older one still applies.
    CHECK(expectLine(fixture.send(2, "RAPTOR:1:5|MUTE-2-5-0"), "RAPTOR:1:5|0~MUTE-2-5-2~groups:stage~groups.stage.mute:1"));
}

void testNoSessionIs440WithoutState() {
    Fixture fixture;
    CHECK(expectLine(fixture.send(9, "RAPTOR:1:3|MUTE-2-5-1~group:stage"),
                     "RAPTOR:1:3|440~MUTE-2-5-1~error:no session for this connection"));
}

void testUnknownClientGetsEmptyState() {
    Fixture fixture;
    fixture.registerClient(1, kStranger, 1009);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:3|MUTE-2-5-0"), "RAPTOR:1:3|0~MUTE-2-5-1~groups:"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:4|DEAF-2-7-1~group:stage"), "RAPTOR:1:4|0~DEAF-2-7-1~groups:"));
    CHECK(fixture.stateDb.getClientStates(kStranger).empty());
}

void testOlderFrameIdIsSkipped() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:6|UNMUTE-2-6-1~group:foh"),
                     "RAPTOR:1:6|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:0"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:5|MUTE-2-5-1~group:foh"),
                     "RAPTOR:1:5|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:0"));
    CHECK(!fixture.stateDb.getGroupState(kAnna, "foh").mute);
}

void testAllGroupsCommandIsComparedPerGroup() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.send(1, "RAPTOR:1:10|MUTE-2-5-1~group:stage");
    // Stage has id 10 stored and is skipped; foh has none and is applied.
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:8|UNMUTE-2-6-0"),
                     "RAPTOR:1:8|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:0"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:9|MUTE-2-5-1~group:foh"),
                     "RAPTOR:1:9|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:7|UNMUTE-2-6-1~group:foh"),
                     "RAPTOR:1:7|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1"));
    // Deaf ids are stored apart from mute ids.
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:2|DEAF-2-7-1~group:stage"),
                     "RAPTOR:1:2|0~DEAF-2-7-3~groups:stage,foh~groups.stage.deaf:1~groups.foh.deaf:0"));
}

void testInstanceChangeResetsFrameIds() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.send(1, "RAPTOR:1:10|MUTE-2-5-1~group:stage");
    fixture.registerClient(2, kAnna, 1001); // same instance: ids kept
    fixture.send(2, "RAPTOR:1:3|UNMUTE-2-6-1~group:stage");
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
    fixture.registerClient(3, kAnna, 1001, "fedcba9876543210");
    CHECK(expectLine(fixture.send(3, "RAPTOR:1:2|UNMUTE-2-6-1~group:stage"),
                     "RAPTOR:1:2|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:1"));
}

void testSaveFailureIs500WithState() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.isSaveFailing = true;
    const std::string response = fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage");
    CHECK(response.rfind("RAPTOR:1:3|500~MUTE-2-5-4~error:", 0) == 0);
    CHECK(response.ends_with("~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:1"));
    // A failed command stores no frame id.
    fixture.isSaveFailing = false;
    fixture.send(1, "RAPTOR:1:2|MUTE-2-5-1~group:stage");
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
}

void testMutedSourceLeavesOtherMixes() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(fixture.getMixIds(kBen) == std::vector<std::string>{kAnna});
    fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage");
    CHECK(fixture.getMixIds(kBen).empty());
    fixture.send(1, "RAPTOR:1:4|UNMUTE-2-6-0");
    CHECK(fixture.getMixIds(kBen) == std::vector<std::string>{kAnna});
}

void testDeafListenerHearsNothing() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.send(2, "RAPTOR:1:3|DEAF-2-7-0");
    CHECK(fixture.graph.latestRouting->isSilent(kBen));
    CHECK(fixture.getMixIds(kAnna) == std::vector<std::string>{kBen});
}

void testReplacedFileSaveCountsAsApplied() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.isSaveReplacingFile = true;
    const std::string response = fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage");
    CHECK(response.rfind("RAPTOR:1:3|0~MUTE-2-5-", 0) == 0);
    CHECK(response.find("groups.stage.mute:1") != std::string::npos);
    CHECK(!fixture.logLines.empty());
    // The frame id was stored, so an older command is skipped.
    fixture.isSaveReplacingFile = false;
    fixture.send(1, "RAPTOR:1:2|UNMUTE-2-6-1~group:stage");
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
}

void testReplacedFileSaveStillSendsServerState() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.isSaveReplacingFile = true;
    CHECK(fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true) == 0);
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:1|MUTE-2-5-1~group:stage"});
    CHECK(!fixture.logLines.empty());
}

void testMalformedIdsAre422() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    for (const std::string badClientId : {"", "not-a-uuid", "3F2B8C1E-9D4A-4E7B-8F21-6C5D0A9B7E13"}) {
        CHECK(fixture.send(1, "RAPTOR:1:1|SEND-TO-4-1-2~client:" + badClientId + "~exclusive:0").rfind("RAPTOR:1:1|422~", 0) == 0);
        CHECK(fixture.send(1, "RAPTOR:1:3|ALARM-4-3-2~client:" + badClientId + "~duration:5").rfind("RAPTOR:1:3|422~", 0) == 0);
    }
    for (const std::string& badGroupId : {std::string(), std::string("UPPER"), std::string("a.b"), std::string(33, 'a')}) {
        CHECK(fixture.send(1, "RAPTOR:1:2|SEND-TO-4-1-2~group:" + badGroupId + "~exclusive:0").rfind("RAPTOR:1:2|422~", 0) == 0);
        CHECK(fixture.send(1, "RAPTOR:1:4|MUTE-2-5-1~group:" + badGroupId).rfind("RAPTOR:1:4|422~", 0) == 0);
        CHECK(fixture.send(1, "RAPTOR:1:5|UNDEAF-2-8-1~group:" + badGroupId).rfind("RAPTOR:1:5|422~", 0) == 0);
    }
    CHECK(fixture.link.takeNewLines().empty());
}

void testServerStateAppliesAndSends() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true) == 0);
    CHECK(fixture.stateDb.getGroupState(kAnna, "stage").mute);
    CHECK(fixture.getMixIds(kBen).empty());
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:1|MUTE-2-5-1~group:stage"});
    CHECK(fixture.link.sentRequests.back().connectionId == 1);
    CHECK(fixture.commands.requestClientState(kBen, control::StateKind::Deaf, std::nullopt, true) == 0);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:2|DEAF-2-7-0"});
    CHECK(fixture.link.sentRequests.back().connectionId == 2);
    // The server change stores no client frame id, so the client's next command applies.
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:1|UNMUTE-2-6-1~group:stage"),
                     "RAPTOR:1:1|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:1"));
}

void testServerStateRejectsUnknownTargets() {
    Fixture fixture;
    fixture.registerClient(2, kBen, 1002);
    CHECK(fixture.commands.requestClientState(kStranger, control::StateKind::Mute, std::nullopt, true) == 404);
    CHECK(fixture.commands.requestClientState(kBen, control::StateKind::Mute, "foh", true) == 404);
    CHECK(fixture.commands.requestClientState(kBen, control::StateKind::Mute, "monitors", true) == 404);
    CHECK(fixture.stateDb.getClientStates(kBen).empty());
    fixture.isSaveFailing = true;
    CHECK(fixture.commands.requestClientState(kBen, control::StateKind::Mute, "stage", true) == 500);
    CHECK(fixture.link.takeNewLines().empty());
}

void testServerStateWithoutSessionOnlyChangesDb() {
    Fixture fixture;
    CHECK(fixture.commands.requestClientState(kCleo, control::StateKind::Deaf, "foh", true) == 0);
    CHECK(fixture.stateDb.getGroupState(kCleo, "foh").deaf);
    fixture.tickAfter(2s);
    CHECK(fixture.link.takeNewLines().empty());
}

void testServerStateRetriesUntilResponse() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true);
    CHECK(fixture.link.takeNewLines().size() == 1);
    fixture.tickAfter(500ms);
    CHECK(fixture.link.takeNewLines().empty());
    fixture.tickAfter(500ms);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:2|MUTE-2-5-1~group:stage"});
    fixture.link.answer(1, std::nullopt); // a timeout does not end the retries
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().size() == 1);
    fixture.link.answer(0, 0); // a response to any attempt counts
    fixture.tickAfter(1s);
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().empty());
}

void testServerStateErrorResponseEndsRetries() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true);
    CHECK(fixture.link.takeNewLines().size() == 1);
    fixture.link.answer(0, 422);
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().empty());
    CHECK(!fixture.logLines.empty());
}

void testServerStateRetriesEndWithSession() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true);
    fixture.commands.requestClientState(kBen, control::StateKind::Mute, "stage", true);
    fixture.send(1, "RAPTOR:1:5|BYE-1-3-1~clientId:" + kAnna);
    fixture.registerClient(3, kBen, 1002); // replaced
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().empty());
}

void testNewerServerCommandReplacesSlots() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, std::nullopt, false);
    fixture.link.takeNewLines();
    fixture.link.answer(0, 0); // the replaced slot's attempt no longer counts
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:3|UNMUTE-2-6-0"});
    // A group command splits the all-groups slot first.
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", true);
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    std::vector<std::string> retriedLines = fixture.link.takeNewLines();
    std::ranges::sort(retriedLines);
    CHECK(retriedLines == (std::vector<std::string>{"RAPTOR:1:5|UNMUTE-2-6-1~group:foh", "RAPTOR:1:6|MUTE-2-5-1~group:stage"}) ||
          retriedLines == (std::vector<std::string>{"RAPTOR:1:5|MUTE-2-5-1~group:stage", "RAPTOR:1:6|UNMUTE-2-6-1~group:foh"}));
    // Deaf slots are apart from mute slots.
    fixture.commands.requestClientState(kAnna, control::StateKind::Deaf, std::nullopt, true);
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().size() == 3);
}

void testCrossingClientCommandDropsServerSlot() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", false);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage"),
                     "RAPTOR:1:3|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1"));
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines().empty());
}

void testCrossingClientCommandSplitsAllGroupsSlot() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, std::nullopt, false);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:3|MUTE-2-5-1~group:stage"),
                     "RAPTOR:1:3|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:0"));
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:2|UNMUTE-2-6-1~group:foh"});
}

void testSkippedClientCommandKeepsServerSlot() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.send(1, "RAPTOR:1:5|MUTE-2-5-1~group:stage");
    fixture.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", false);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:4|MUTE-2-5-1~group:stage"),
                     "RAPTOR:1:4|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:1"));
    fixture.link.takeNewLines();
    fixture.tickAfter(1s);
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:2|UNMUTE-2-6-1~group:stage"});
}

void testSendToGroupExclusive() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.registerClient(3, kCleo, 1003);
    CHECK(fixture.getMixIds(kCleo).empty()); // Anna is muted in foh
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1"), "RAPTOR:1:10|0~SEND-TO-4-1-0"));
    CHECK(fixture.getMixIds(kCleo) == std::vector<std::string>{kAnna});
    CHECK(fixture.getMixIds(kBen).empty());
}

void testSendToClientKeepsGroups() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.registerClient(3, kCleo, 1003);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:11|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:0"), "RAPTOR:1:11|0~SEND-TO-4-1-0"));
    CHECK(fixture.getMixIds(kCleo) == std::vector<std::string>{kAnna});
    CHECK(fixture.getMixIds(kBen) == std::vector<std::string>{kAnna});
}

void testNewSendToReplacesAndSendStopEnds() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    fixture.registerClient(3, kCleo, 1003);
    fixture.send(1, "RAPTOR:1:10|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:1");
    fixture.send(1, "RAPTOR:1:11|SEND-TO-4-1-2~group:stage~exclusive:1");
    CHECK(fixture.getMixIds(kCleo).empty());
    CHECK(fixture.getMixIds(kBen) == std::vector<std::string>{kAnna});
    fixture.send(1, "RAPTOR:1:12|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:1");
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:14|SEND-STOP-4-2-0"), "RAPTOR:1:14|0~SEND-STOP-4-2-0"));
    CHECK(fixture.getMixIds(kCleo).empty());
    CHECK(fixture.getMixIds(kBen) == std::vector<std::string>{kAnna});
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:15|SEND-STOP-4-2-0"), "RAPTOR:1:15|0~SEND-STOP-4-2-0"));
}

void testSendToDeafRules() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(3, kCleo, 1003);
    fixture.send(3, "RAPTOR:1:2|DEAF-2-7-1~group:foh");
    fixture.send(1, "RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1");
    CHECK(fixture.getMixIds(kCleo).empty());
    fixture.send(1, "RAPTOR:1:11|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:1");
    CHECK(fixture.getMixIds(kCleo) == std::vector<std::string>{kAnna});
}

void testSendToArgErrors() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:13|SEND-TO-4-1-3~client:" + kBen + "~group:foh~exclusive:0"),
                     "RAPTOR:1:13|422~SEND-TO-4-1-1~error:client and group both given"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:14|SEND-TO-4-1-1~exclusive:0"),
                     "RAPTOR:1:14|422~SEND-TO-4-1-1~error:client or group required"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:15|SEND-TO-4-1-1~group:foh"),
                     "RAPTOR:1:15|422~SEND-TO-4-1-1~error:exclusive must be 0 or 1"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:16|SEND-TO-4-1-2~group:foh~exclusive:yes"),
                     "RAPTOR:1:16|422~SEND-TO-4-1-1~error:exclusive must be 0 or 1"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:17|SEND-TO-4-1-2~group:monitors~exclusive:0"),
                     "RAPTOR:1:17|404~SEND-TO-4-1-1~error:unknown group"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:18|SEND-TO-4-1-2~client:" + kStranger + "~exclusive:0"),
                     "RAPTOR:1:18|404~SEND-TO-4-1-1~error:unknown client"));
}

void testSendToNeedsKnownSession() {
    Fixture fixture;
    CHECK(expectLine(fixture.send(9, "RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1"),
                     "RAPTOR:1:10|440~SEND-TO-4-1-1~error:no session for this connection"));
    CHECK(expectLine(fixture.send(9, "RAPTOR:1:11|SEND-STOP-4-2-0"),
                     "RAPTOR:1:11|440~SEND-STOP-4-2-1~error:no session for this connection"));
    fixture.registerClient(1, kStranger, 1009);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:12|SEND-TO-4-1-2~group:foh~exclusive:1"),
                     "RAPTOR:1:12|403~SEND-TO-4-1-1~error:unknown client"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:13|SEND-STOP-4-2-0"), "RAPTOR:1:13|0~SEND-STOP-4-2-0"));
}

void testSendToEndsWithSession() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(3, kCleo, 1003);
    fixture.send(1, "RAPTOR:1:10|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:1");
    fixture.registerClient(2, kAnna, 1001); // replaced
    CHECK(fixture.getMixIds(kCleo).empty());
    fixture.send(2, "RAPTOR:1:11|SEND-TO-4-1-2~client:" + kCleo + "~exclusive:1");
    CHECK(fixture.getMixIds(kCleo) == std::vector<std::string>{kAnna});
    fixture.send(2, "RAPTOR:1:12|BYE-1-3-1~clientId:" + kAnna);
    fixture.registerClient(4, kAnna, 1001);
    CHECK(fixture.getMixIds(kCleo).empty());
}

void testAlarmIsForwardedToTarget() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:15|ALARM-4-3-2~client:" + kBen + "~duration:5"), "RAPTOR:1:15|0~ALARM-4-3-0"));
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:1|ALARM-4-3-2~from:" + kAnna + "~duration:5"});
    CHECK(fixture.link.sentRequests.back().connectionId == 2);
    fixture.link.answer(0, std::nullopt); // not retried
    fixture.tickAfter(2s);
    CHECK(fixture.link.takeNewLines().empty());
    // The sender itself may be the target; duration 0 stops an alarm.
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:16|ALARM-4-3-2~client:" + kAnna + "~duration:0"), "RAPTOR:1:16|0~ALARM-4-3-0"));
    CHECK(fixture.link.takeNewLines() == std::vector<std::string>{"RAPTOR:1:2|ALARM-4-3-2~from:" + kAnna + "~duration:0"});
    CHECK(fixture.link.sentRequests.back().connectionId == 1);
}

void testAlarmToOfflineTargetIs480() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    fixture.registerClient(2, kBen, 1002);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:16|ALARM-4-3-2~client:" + kCleo + "~duration:10"),
                     "RAPTOR:1:16|480~ALARM-4-3-1~error:target not connected"));
    fixture.handler.onDisconnected(2); // the session stays without a connection
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:17|ALARM-4-3-2~client:" + kBen + "~duration:10"),
                     "RAPTOR:1:17|480~ALARM-4-3-1~error:target not connected"));
    CHECK(fixture.link.takeNewLines().empty());
}

void testAlarmErrors() {
    Fixture fixture;
    CHECK(expectLine(fixture.send(9, "RAPTOR:1:1|ALARM-4-3-2~client:" + kBen + "~duration:5"),
                     "RAPTOR:1:1|440~ALARM-4-3-1~error:no session for this connection"));
    fixture.registerClient(1, kAnna, 1001);
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:2|ALARM-4-3-2~client:" + kStranger + "~duration:5"),
                     "RAPTOR:1:2|404~ALARM-4-3-1~error:unknown client"));
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:3|ALARM-4-3-1~duration:5"),
                     "RAPTOR:1:3|422~ALARM-4-3-1~error:client required"));
    for (const std::string durationText : {"61", "", "05", "x", "-1"}) {
        CHECK(expectLine(fixture.send(1, "RAPTOR:1:4|ALARM-4-3-2~client:" + kAnna + "~duration:" + durationText),
                         "RAPTOR:1:4|422~ALARM-4-3-1~error:duration must be 0..60"));
    }
    CHECK(expectLine(fixture.send(1, "RAPTOR:1:5|ALARM-4-3-1~client:" + kAnna),
                     "RAPTOR:1:5|422~ALARM-4-3-1~error:duration must be 0..60"));
    fixture.registerClient(2, kStranger, 1009);
    CHECK(expectLine(fixture.send(2, "RAPTOR:1:6|ALARM-4-3-2~client:" + kAnna + "~duration:5"),
                     "RAPTOR:1:6|403~ALARM-4-3-1~error:unknown client"));
    CHECK(fixture.link.takeNewLines().empty());
}

void testVolumeAndGainRequests() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(fixture.commands.requestClientVolume(kAnna, 80));
    CHECK(fixture.commands.requestClientGain(kAnna, 120));
    CHECK(fixture.link.takeNewLines() ==
          (std::vector<std::string>{"RAPTOR:1:1|SET-VOLUME-2-1-1~volume:80", "RAPTOR:1:2|SET-GAIN-2-2-1~gain:120"}));
    CHECK(fixture.link.sentRequests.back().connectionId == 1);
    fixture.link.answer(1, 422);
    CHECK(fixture.logLines.size() == 1);
    fixture.tickAfter(2s); // not retried
    CHECK(fixture.link.takeNewLines().empty());
}

void testVolumeAndGainNeedConnectedClientAndRange() {
    Fixture fixture;
    fixture.registerClient(1, kAnna, 1001);
    CHECK(!fixture.commands.requestClientVolume(kAnna, 201));
    CHECK(!fixture.commands.requestClientGain(kAnna, -1));
    CHECK(!fixture.commands.requestClientVolume(kCleo, 100));
    CHECK(fixture.commands.requestClientGain(kAnna, 0));
    CHECK(fixture.commands.requestClientVolume(kAnna, 200));
    CHECK(fixture.link.takeNewLines().size() == 2);
}

} // namespace

int main() {
    testMuteGroupAnswersFullState();
    testUnmuteWithoutGroupCoversAllGroups();
    testDeafAnswersDeafState();
    testUnknownOrForeignGroupIs404ForWholeCommand();
    testNoSessionIs440WithoutState();
    testUnknownClientGetsEmptyState();
    testOlderFrameIdIsSkipped();
    testAllGroupsCommandIsComparedPerGroup();
    testInstanceChangeResetsFrameIds();
    testSaveFailureIs500WithState();
    testMutedSourceLeavesOtherMixes();
    testDeafListenerHearsNothing();
    testReplacedFileSaveCountsAsApplied();
    testReplacedFileSaveStillSendsServerState();
    testMalformedIdsAre422();
    testServerStateAppliesAndSends();
    testServerStateRejectsUnknownTargets();
    testServerStateWithoutSessionOnlyChangesDb();
    testServerStateRetriesUntilResponse();
    testServerStateErrorResponseEndsRetries();
    testServerStateRetriesEndWithSession();
    testNewerServerCommandReplacesSlots();
    testCrossingClientCommandDropsServerSlot();
    testCrossingClientCommandSplitsAllGroupsSlot();
    testSkippedClientCommandKeepsServerSlot();
    testSendToGroupExclusive();
    testSendToClientKeepsGroups();
    testNewSendToReplacesAndSendStopEnds();
    testSendToDeafRules();
    testSendToArgErrors();
    testSendToNeedsKnownSession();
    testSendToEndsWithSession();
    testAlarmIsForwardedToTarget();
    testAlarmToOfflineTargetIs480();
    testAlarmErrors();
    testVolumeAndGainRequests();
    testVolumeAndGainNeedConnectedClientAndRange();
    std::cout << "server_commands: all tests passed\n";
    return 0;
}
