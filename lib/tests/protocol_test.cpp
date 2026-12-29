#include "check.hpp"
#include "protocol/Frame.hpp"

#include <string>
#include <vector>

using namespace protocol;

namespace {

// Every valid example line from commands.md.
const std::vector<std::string> kExampleLines = {
    R"(RAPTOR:1:1|0~REGISTER-1-1-25~serverRtpPort:5004~versions:1~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:~clients:)",
    R"(RAPTOR:1:1|0~REGISTER-1-1-35~serverRtpPort:5004~versions:1~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage,foh~groups.stage.name:Stage\c left\pright~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~groups.foh.name:FOH~groups.foh.mute:1~groups.foh.deaf:0~groups.foh.volume:80~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01,7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben~clients.7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f.name:Cleo)",
    R"(RAPTOR:1:1|409~REGISTER-1-1-1~error:ssrc in use)",
    R"(RAPTOR:1:1|REGISTER-1-1-6~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000~ssrc:2864434397~link:wifi~appVersion:2.0.0)",
    R"(RAPTOR:1:10|0~SEND-TO-4-1-0)",
    R"(RAPTOR:1:10|SEND-TO-4-1-2~group:foh~exclusive:1)",
    R"(RAPTOR:1:11|0~SEND-TO-4-1-0)",
    R"(RAPTOR:1:11|SEND-TO-4-1-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~exclusive:0)",
    R"(RAPTOR:1:12|0~CONF-CHG-3-1-0)",
    R"(RAPTOR:1:12|CONF-CHG-3-1-28~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage~groups.stage.name:Stage~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben)",
    R"(RAPTOR:1:13|422~SEND-TO-4-1-1~error:client and group both given)",
    R"(RAPTOR:1:13|SEND-TO-4-1-3~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~group:foh~exclusive:0)",
    R"(RAPTOR:1:14|0~SEND-STOP-4-2-0)",
    R"(RAPTOR:1:14|SEND-STOP-4-2-0)",
    R"(RAPTOR:1:15|0~ALARM-4-3-0)",
    R"(RAPTOR:1:15|ALARM-4-3-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~duration:5)",
    R"(RAPTOR:1:16|480~ALARM-4-3-1~error:target not connected)",
    R"(RAPTOR:1:16|ALARM-4-3-2~client:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01~duration:10)",
    R"(RAPTOR:1:17|400~MUTE-2-5-1~error:argc 2 but 1 args)",
    R"(RAPTOR:1:2|0~PING-1-2-0)",
    R"(RAPTOR:1:2|440~PING-1-2-1~error:no session for this connection)",
    R"(RAPTOR:1:2|PING-1-2-1~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13)",
    R"(RAPTOR:1:20|400~ERROR-0-0-1~error:bad name)",
    R"(RAPTOR:1:21|505~PING-1-2-2~error:version 1 only~versions:1)",
    R"(RAPTOR:1:3|0~MUTE-2-5-3~groups:stage,foh~groups.stage.mute:1~groups.foh.mute:1)",
    R"(RAPTOR:1:3|MUTE-2-5-1~group:stage)",
    R"(RAPTOR:1:4|0~BYE-1-3-0)",
    R"(RAPTOR:1:4|0~UNMUTE-2-6-3~groups:stage,foh~groups.stage.mute:0~groups.foh.mute:0)",
    R"(RAPTOR:1:4|BYE-1-3-2~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~reason:shutdown)",
    R"(RAPTOR:1:4|UNMUTE-2-6-0)",
    R"(RAPTOR:1:5|0~SET-VOLUME-2-1-0)",
    R"(RAPTOR:1:5|SET-VOLUME-2-1-1~volume:80)",
    R"(RAPTOR:1:6|0~RELOAD-3-2-0)",
    R"(RAPTOR:1:6|0~SET-GAIN-2-2-0)",
    R"(RAPTOR:1:6|460~RELOAD-3-2-1~error:server.hcl\c12\c unknown block "grp")",
    R"(RAPTOR:1:6|RELOAD-3-2-0)",
    R"(RAPTOR:1:6|SET-GAIN-2-2-1~gain:120)",
    R"(RAPTOR:1:7|0~ALARM-4-3-0)",
    R"(RAPTOR:1:7|0~DEAF-2-7-3~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:1)",
    R"(RAPTOR:1:7|ALARM-4-3-2~from:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~duration:5)",
    R"(RAPTOR:1:7|DEAF-2-7-1~group:foh)",
    R"(RAPTOR:1:8|404~UNDEAF-2-8-4~error:unknown group~groups:stage,foh~groups.stage.deaf:0~groups.foh.deaf:1)",
    R"(RAPTOR:1:8|UNDEAF-2-8-1~group:monitors)",
    R"(RAPTOR:1:9|0~BYE-1-3-0)",
    R"(RAPTOR:1:9|BYE-1-3-1~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13)",
};

DecodeError getError(const std::string& line) {
    DecodeResult result = decode(line);
    CHECK(!result.isOk());
    return *result.error;
}

void testExamplesRoundTrip() {
    CHECK(kExampleLines.size() >= 15);
    for (const std::string& line : kExampleLines) {
        DecodeResult result = decode(line + "\n");
        if (!result.isOk()) std::fprintf(stderr, "%s -> %u %s\n", line.c_str(), result.error->code, result.error->message.c_str());
        CHECK(result.isOk());
        CHECK(encode(*result.frame) == line + "\n");
    }
}

void testDecodeRequestFields() {
    DecodeResult result = decode("RAPTOR:1:7|SEND-TO-4-1-2~group:foh~exclusive:1\n");
    CHECK(result.isOk());
    const Frame& frame = *result.frame;
    CHECK(!frame.isResponse());
    CHECK(frame.version == 1);
    CHECK(frame.frameId == 7);
    CHECK(frame.command == "SEND-TO");
    CHECK(frame.commandClass == 4);
    CHECK(frame.commandId == 1);
    CHECK(frame.args.size() == 2);
    CHECK(frame.args[0].first == "group" && frame.args[0].second == "foh");
    CHECK(*frame.getArg("exclusive") == "1");
    CHECK(frame.getArg("nope") == nullptr);
}

void testDecodeResponseFields() {
    DecodeResult result = decode("RAPTOR:1:5|404~UNDEAF-2-8-1~error:unknown group\n");
    CHECK(result.isOk());
    CHECK(result.frame->isResponse());
    CHECK(*result.frame->responseCode == 404);
    CHECK(result.frame->command == "UNDEAF");
}

void testDecodeAcceptsLineWithoutLf() {
    CHECK(decode("RAPTOR:1:2|PING-1-2-0").isOk());
}

void testEmptyValueIsPresent() {
    DecodeResult result = decode("RAPTOR:1:1|MUTE-2-5-1~group:\n");
    CHECK(result.isOk());
    CHECK(result.frame->getArg("group") != nullptr);
    CHECK(result.frame->getArg("group")->empty());
}

void testEscapeRoundTrip() {
    const std::string everySpecial = "a\\b|c~d:e\nf\rg";
    std::string escapedText = escapeValue(everySpecial);
    CHECK(escapedText == "a\\\\b\\pc\\wd\\ce\\nf\\rg");
    CHECK(unescapeValue(escapedText) == everySpecial);
    CHECK(escapeValue("Stage: left|right") == "Stage\\c left\\pright");
    CHECK(unescapeValue("") == std::string());
}

void testUnescapeRejectsBadEscapes() {
    CHECK(!unescapeValue("abc\\").has_value());
    CHECK(!unescapeValue("a\\xb").has_value());
}

void testEscapedValueInFrame() {
    Frame frame;
    frame.frameId = 3;
    frame.command = "MUTE";
    frame.commandClass = 2;
    frame.commandId = 5;
    frame.args = {{"group", "a|b~c:d\\e\nf"}};
    std::string line = encode(frame);
    CHECK(line == "RAPTOR:1:3|MUTE-2-5-1~group:a\\pb\\wc\\cd\\\\e\\nf\n");
    CHECK(decode(line).frame->args == frame.args);
}

void testKeyValidation() {
    CHECK(isValidKey("audio.sampleRate"));
    CHECK(isValidKey("clients.a1c4-2b7d.name"));
    CHECK(isValidKey("a_b"));
    CHECK(!isValidKey(""));
    CHECK(!isValidKey("a b"));
    CHECK(!isValidKey("a:b"));
    CHECK(!isValidKey("a~b"));
}

void testBadFrames() {
    // Missing prefix, bad version syntax, bad frame id, no separator.
    CHECK(getError("PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:x:1|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:-1|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:01|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:4294967296|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1 PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|\n").code == 400);
    // Name problems.
    CHECK(getError("RAPTOR:1:20|mute\n").code == 400);
    CHECK(getError("RAPTOR:1:20|PING-1-2\n").code == 400);
    CHECK(getError("RAPTOR:1:20|PING-1-x-0\n").code == 400);
    CHECK(getError("RAPTOR:1:20|-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:20|0\n").code == 400);
    // argc mismatch, both directions.
    CHECK(getError("RAPTOR:1:17|MUTE-2-5-2~group:stage\n").code == 400);
    CHECK(getError("RAPTOR:1:17|MUTE-2-5-0~group:stage\n").code == 400);
    // Args.
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~bad key:x\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a:b\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~:x\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-2~group:a~group:b\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a\\\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a\\q\n").code == 400);
    // Invalid UTF-8 and a CR inside.
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:\xff\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:\xc0\xaf\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a\rb\n").code == 400);
    // Request name with a bad response code.
    CHECK(getError("RAPTOR:1:1|99999999999~PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|0\n").code == 400);
    // Valid multi-byte UTF-8 is fine.
    CHECK(decode("RAPTOR:1:1|MUTE-2-5-1~group:za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\n").isOk());
}

void testErrorCarriesFrameId() {
    DecodeError error = getError("RAPTOR:1:20|mute\n");
    CHECK(error.frameId == 20);
    CHECK(!error.message.empty());
    CHECK(getError("PING\n").frameId == 0);
}

void testUnknownAndMismatchedCommands() {
    CHECK(getError("RAPTOR:1:22|FOO-7-1-0\n").code == 501);
    CHECK(getError("RAPTOR:1:19|MUTE-2-9-0\n").code == 501);
    CHECK(getError("RAPTOR:1:19|MUTE-2-3-0\n").code == 501);
    CHECK(getError("RAPTOR:1:19|ERROR-0-0-0\n").code == 501);
    CHECK(getError("RAPTOR:1:18|UNMUTE-2-5-0\n").code == 400);
    CHECK(getError("RAPTOR:1:18|SEND-TO-4-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:18|SEND-4-1-0\n").code == 400);
}

void testResponsesSkipCommandTableCheck() {
    DecodeResult result = decode("RAPTOR:1:19|501~FOO-7-1-1~error:x\n");
    CHECK(result.isOk());
    CHECK(result.frame->command == "FOO" && result.frame->commandClass == 7 && result.frame->commandId == 1);
    CHECK(decode("RAPTOR:1:19|0~MUTE-2-3-0\n").isOk());
    CHECK(decode("RAPTOR:1:19|0~UNMUTE-2-5-0\n").isOk());
    // Structure is still checked.
    CHECK(getError("RAPTOR:1:19|501~FOO-7-1-0~error:x\n").code == 400);
    CHECK(getError("RAPTOR:1:19|501~FOO-7-1-2~error:x\n").code == 400);
    CHECK(getError("RAPTOR:1:19|501~foo-7-1-0\n").code == 400);
    CHECK(getError("RAPTOR:1:19|501~FOO-7-1-1~error:x~error:y\n").code == 400);
}

void testResponseErrorsAreNotAnswerable() {
    CHECK(getError("RAPTOR:1:19|501~FOO-7-1-2~error:x\n").isAnswerable() == false);
    CHECK(getError("RAPTOR:1:19|99999999999~PING-1-2-0\n").isAnswerable() == false);
    CHECK(getError("RAPTOR:1:19|PING-1-2-1\n").isAnswerable());
    CHECK(getError("garbage\n").isAnswerable());
    // Only <digits>~ makes a response.
    CHECK(getError("RAPTOR:1:5|1PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:5|1PING-1-2-0\n").isAnswerable());
    // Prefix errors on a response-looking body are not answered.
    CHECK(getError("RAPTOR:x:1|0~PING-1-2-0\n").isAnswerable() == false);
    CHECK(getError("RAPTOR:1:x|0~PING-1-2-0\n").isAnswerable() == false);
    CHECK(getError("RAPTOR:x:1|PING-1-2-0\n").isAnswerable());
}

void testVersionErrorListsVersions() {
    DecodeError versionError = getError("RAPTOR:2:7|PING-1-2-0\n");
    CHECK(versionError.code == 505);
    Frame errorResponse = makeErrorResponse(versionError);
    const std::string* versions = errorResponse.getArg("versions");
    CHECK(versions != nullptr && *versions == "1");
}

void testErrorCarriesParsedCommand() {
    DecodeError unknownError = getError("RAPTOR:1:22|FOO-7-1-0\n");
    CHECK(unknownError.parsedCommand.has_value());
    CHECK(unknownError.parsedCommand->command == "FOO");
    CHECK(unknownError.parsedCommand->commandClass == 7 && unknownError.parsedCommand->commandId == 1);
    CHECK(encode(makeErrorResponse(unknownError)) == "RAPTOR:1:22|501~FOO-7-1-1~error:unknown command\n");

    DecodeError mismatchError = getError("RAPTOR:1:18|SEND-4-1-0\n");
    CHECK(mismatchError.parsedCommand.has_value() && mismatchError.parsedCommand->command == "SEND");
    CHECK(encode(makeErrorResponse(mismatchError)) == "RAPTOR:1:18|400~SEND-4-1-1~error:name does not match class and id\n");

    // The name did not parse: ERROR-0-0.
    DecodeError nameError = getError("RAPTOR:1:20|mute\n");
    CHECK(!nameError.parsedCommand.has_value());
    CHECK(encode(makeErrorResponse(nameError)) == "RAPTOR:1:20|400~ERROR-0-0-1~error:bad name\n");
    CHECK(!getError("PING\n").parsedCommand.has_value());

    // Args problems still report the parsed name.
    DecodeError argError = getError("RAPTOR:1:17|MUTE-2-5-2~group:stage\n");
    CHECK(argError.parsedCommand.has_value() && argError.parsedCommand->command == "MUTE");
    CHECK(getError("RAPTOR:2:21|PING-1-2-0\n").parsedCommand.has_value());
}

void testCommandDirection() {
    CHECK(findCommand(1, 1)->isAcceptedFrom(Side::Client));
    CHECK(!findCommand(1, 1)->isAcceptedFrom(Side::Server));
    CHECK(findCommand(2, 1)->isAcceptedFrom(Side::Server));
    CHECK(!findCommand(2, 1)->isAcceptedFrom(Side::Client));
    CHECK(findCommand(3, 1)->isAcceptedFrom(Side::Server));
    CHECK(!findCommand(3, 1)->isAcceptedFrom(Side::Client));
    CHECK(!findCommand(4, 1)->isAcceptedFrom(Side::Server));
    CHECK(findCommand(2, 5)->isAcceptedFrom(Side::Client) && findCommand(2, 5)->isAcceptedFrom(Side::Server));
    CHECK(findCommand(1, 3)->isAcceptedFrom(Side::Client) && findCommand(1, 3)->isAcceptedFrom(Side::Server));
    CHECK(findCommand(4, 3)->isAcceptedFrom(Side::Client) && findCommand(4, 3)->isAcceptedFrom(Side::Server));
    // Decode itself does not look at direction.
    CHECK(decode("RAPTOR:1:5|SET-VOLUME-2-1-0\n").isOk());
}

void testRawSeparatorAndLfInside() {
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a|b\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-2-0|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|0~PING-1-2-1~x:a|b\n").code == 400);
    CHECK(getError("RAPTOR:1:1|MUTE-2-5-1~group:a\nb\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-2-0\n\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-2-0\nRAPTOR:1:2|PING-1-2-0\n").code == 400);
}

void testNumberGrammar() {
    CHECK(getError("RAPTOR:1:1|PING-01-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-02-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-2-00\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-2-4294967296\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-4294967296-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|PING-1-4294967296-0\n").code == 400);
    CHECK(getError("RAPTOR:01:1|PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|1PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|00~PING-1-2-0\n").code == 400);
    CHECK(getError("RAPTOR:1:1|4294967296~PING-1-2-0\n").code == 400);
    CHECK(decode("RAPTOR:1:4294967295|PING-1-2-0\n").isOk());
}

void testResponseStructure() {
    CHECK(getError("RAPTOR:1:1|0~PING-1-2-1\n").code == 400);
    CHECK(getError("RAPTOR:1:1|0~PING-1-2-0~error:x\n").code == 400);
    DecodeResult result = decode("RAPTOR:1:1|0~BYE-1-3-1~error:\n");
    CHECK(result.isOk());
    CHECK(result.frame->getArg("error") != nullptr && result.frame->getArg("error")->empty());
}

void testBadVersion() {
    DecodeError error = getError("RAPTOR:2:21|PING-1-2-0\n");
    CHECK(error.code == 505);
    CHECK(error.frameId == 21);
    CHECK(getError("RAPTOR:0:21|PING-1-2-0\n").code == 505);
}

void testResponseVersionIsNotChecked() {
    DecodeResult pingResult = decode("RAPTOR:2:1|0~PING-1-2-0\n");
    CHECK(pingResult.isOk());
    CHECK(pingResult.frame->version == 2);
    CHECK(decode("RAPTOR:2:21|505~PING-1-2-2~error:version 2 not supported~versions:1\n").isOk());
    CHECK(decode("RAPTOR:7:1|0~PING-1-2-0\n").isOk());
    CHECK(getError("RAPTOR:x:1|0~PING-1-2-0\n").code == 400);
}

void testErrorResponseIsAccepted() {
    DecodeResult result = decode("RAPTOR:1:20|400~ERROR-0-0-1~error:bad name\n");
    CHECK(result.isOk());
    CHECK(result.frame->command == "ERROR");
}

void testFrameTooLong() {
    std::string longLine = "RAPTOR:1:1|MUTE-2-5-1~group:" + std::string(kMaxFrameBytes, 'a') + "\n";
    CHECK(getError(longLine).code == 413);
    std::string prefix = "RAPTOR:1:1|MUTE-2-5-1~group:";
    std::string exactLine = prefix + std::string(kMaxFrameBytes - prefix.size() - 1, 'a') + "\n";
    CHECK(exactLine.size() == kMaxFrameBytes);
    CHECK(decode(exactLine).isOk());
    CHECK(getError(exactLine + "a").code == 413);
}

void testCommandTable() {
    const CommandInfo* sendTo = findCommand(4, 1);
    CHECK(sendTo != nullptr && sendTo->command == "SEND-TO");
    CHECK(findCommand(3, 1)->command == "CONF-CHG");
    CHECK(findCommand(2, 8)->command == "UNDEAF");
    CHECK(findCommand(0, 0)->command == "ERROR");
    CHECK(findCommand(2, 3) == nullptr);
    CHECK(findCommand(9, 1) == nullptr);
}

void testMakeResponses() {
    Frame request = *decode("RAPTOR:1:9|BYE-1-3-1~clientId:x\n").frame;
    Frame response = makeResponse(request, 0);
    CHECK(encode(response) == "RAPTOR:1:9|0~BYE-1-3-0\n");
    Frame errorFrame = makeErrorResponse(20, 400, "bad name");
    CHECK(encode(errorFrame) == "RAPTOR:1:20|400~ERROR-0-0-1~error:bad name\n");
    CHECK(decode(encode(errorFrame)).isOk());
}

void testSplitterSplitChunks() {
    LineSplitter splitter;
    CHECK(splitter.feed("RAPTOR:1:2|PI").empty());
    CHECK(splitter.feed("NG-1-2-0").empty());
    auto lines = splitter.feed("\nRAPTOR");
    CHECK(lines.size() == 1);
    CHECK(lines[0].text == "RAPTOR:1:2|PING-1-2-0" && !lines[0].isTooLong);
    lines = splitter.feed(":1:3|RELOAD-3-2-0\n");
    CHECK(lines.size() == 1 && lines[0].text == "RAPTOR:1:3|RELOAD-3-2-0");
}

void testSplitterManyLinesPerChunk() {
    LineSplitter splitter;
    auto lines = splitter.feed("a\nb\n\nc\npart");
    CHECK(lines.size() == 4);
    CHECK(lines[0].text == "a" && lines[1].text == "b" && lines[2].text.empty() && lines[3].text == "c");
    lines = splitter.feed("ial\n");
    CHECK(lines.size() == 1 && lines[0].text == "partial");
}

void testSplitterOverLongLineRecovers() {
    LineSplitter splitter;
    auto lines = splitter.feed(std::string(kMaxFrameBytes, 'x'));
    CHECK(lines.size() == 1 && lines[0].isTooLong);
    CHECK(splitter.feed(std::string(1000, 'y')).empty());
    lines = splitter.feed("zz\nRAPTOR:1:2|PING-1-2-0\n");
    CHECK(lines.size() == 1);
    CHECK(lines[0].text == "RAPTOR:1:2|PING-1-2-0" && !lines[0].isTooLong);
}

void testSplitterLimitBoundary() {
    LineSplitter splitter;
    // 65535 bytes plus LF is exactly the limit.
    auto lines = splitter.feed(std::string(kMaxFrameBytes - 1, 'x') + "\n");
    CHECK(lines.size() == 1 && !lines[0].isTooLong && lines[0].text.size() == kMaxFrameBytes - 1);
    // One byte more is too long, reported even though the LF is in the same chunk.
    lines = splitter.feed(std::string(kMaxFrameBytes, 'x') + "\nok\n");
    CHECK(lines.size() == 2 && lines[0].isTooLong && lines[1].text == "ok");
}

void testV2CommandTable() {
    const CommandInfoV2* talk = findCommandV2(2, 3);
    CHECK(talk != nullptr && talk->command == "TALK");
    CHECK(talk->direction == Direction::Both && talk->isSessionRequired && talk->delivery == Delivery::State);
    const CommandInfoV2* registerInfo = findCommandV2(1, 1);
    CHECK(registerInfo->command == "REGISTER" && !registerInfo->isSessionRequired && registerInfo->delivery == Delivery::Resend);
    CHECK(registerInfo->isAcceptedFrom(Side::Client) && !registerInfo->isAcceptedFrom(Side::Server));
    CHECK(findCommandV2(1, 2)->delivery == Delivery::Once);
    CHECK(findCommandV2(2, 5)->command == "SET-LISTEN-VOLUME");
    CHECK(findCommandV2(2, 6)->command == "TALKERS" && findCommandV2(2, 6)->delivery == Delivery::Latest);
    CHECK(!findCommandV2(2, 6)->isAcceptedFrom(Side::Client));
    CHECK(findCommandV2(3, 1)->command == "CONF-CHG" && findCommandV2(3, 1)->delivery == Delivery::Latest);
    CHECK(findCommandV2(3, 3)->command == "ADD-KEY" && findCommandV2(3, 4)->command == "REMOVE-KEY");
    CHECK(findCommandV2(4, 1)->command == "SET-VOLUME" && findCommandV2(4, 2)->command == "SET-GAIN");
    CHECK(findCommandV2(4, 3)->command == "ALARM" && findCommandV2(4, 3)->direction == Direction::Both);
    CHECK(findCommandV2(0, 0)->command == "ERROR");
    CHECK(findCommandV2(2, 7) == nullptr && findCommandV2(9, 1) == nullptr);
}

void testDatagramTrailingLineEnd() {
    const std::string ping = "RAPTOR:2:5|PING-1-2-2~clientId:a~instance:b";
    for (const std::string& datagram : {ping, ping + "\n", ping + "\r\n"}) {
        DecodeResult result = decodeDatagram(datagram);
        CHECK(result.isOk() && result.frame->frameId == 5 && result.frame->version == 2);
        CHECK(result.frame->command == "PING" && result.frame->args.size() == 2);
    }
    CHECK(decodeDatagram(ping + "\n\n").error->code == 400);
    CHECK(decodeDatagram(ping + "\r").error->code == 400);
    CHECK(decodeDatagram("RAPTOR:2:5|PING-1-2-1~clientId:a\rb").error->code == 400);
}

void testDatagramTooLong() {
    std::string prefix = "RAPTOR:2:3|PING-1-2-1~clientId:";
    std::string exactDatagram = prefix + std::string(kMaxDatagramBytes - prefix.size() - 1, 'a') + "\n";
    CHECK(exactDatagram.size() == kMaxDatagramBytes);
    CHECK(decodeDatagram(exactDatagram).isOk());
    DecodeResult tooLong = decodeDatagram(exactDatagram + "a");
    CHECK(tooLong.error->code == 413 && tooLong.error->frameId == 0 && tooLong.error->isAnswerable());
}

void testDatagramCommandChecks() {
    CHECK(decodeDatagram("RAPTOR:2:4|MUTE-2-5-0").error->code == 400);
    CHECK(decodeDatagram("RAPTOR:2:4|JOIN-2-9-0").error->code == 501);
    CHECK(decodeDatagram("RAPTOR:2:4|JOIN-2-9-1").error->code == 501);
    CHECK(decodeDatagram("RAPTOR:2:4|JOIN-2-9-2~a:1~a:2").error->code == 501);
    CHECK(decodeDatagram("RAPTOR:2:4|MUTE-2-5-1~a:\\x").error->code == 400);
    CHECK(decodeDatagram("RAPTOR:2:4|TALK-STOP-2-4-0").isOk());
    DecodeResult v1Frame = decodeDatagram("RAPTOR:1:7|PING-1-2-1~clientId:a");
    CHECK(v1Frame.error->code == 505 && v1Frame.error->frameId == 7);
    Frame response = makeErrorResponseV2(*v1Frame.error);
    CHECK(encodeV2(response) == "RAPTOR:2:7|505~PING-1-2-2~error:version 1 not supported~versions:2");
}

void testEncodeV2() {
    Frame request = *decodeDatagram("RAPTOR:2:9|BYE-1-3-0").frame;
    Frame response = makeResponse(request, 0);
    CHECK(encodeV2(response) == "RAPTOR:2:9|0~BYE-1-3-0");
    CHECK(hasRaptorPrefix("RAPTOR:2:9|BYE-1-3-0") && !hasRaptorPrefix("RAPTO") && !hasRaptorPrefix("GET / HTTP/1.1"));
}

} // namespace

int main() {
    testExamplesRoundTrip();
    testDecodeRequestFields();
    testDecodeResponseFields();
    testDecodeAcceptsLineWithoutLf();
    testEmptyValueIsPresent();
    testEscapeRoundTrip();
    testUnescapeRejectsBadEscapes();
    testEscapedValueInFrame();
    testKeyValidation();
    testBadFrames();
    testErrorCarriesFrameId();
    testUnknownAndMismatchedCommands();
    testBadVersion();
    testErrorResponseIsAccepted();
    testResponseVersionIsNotChecked();
    testResponseStructure();
    testNumberGrammar();
    testRawSeparatorAndLfInside();
    testCommandDirection();
    testErrorCarriesParsedCommand();
    testResponseErrorsAreNotAnswerable();
    testVersionErrorListsVersions();
    testResponsesSkipCommandTableCheck();
    testFrameTooLong();
    testCommandTable();
    testMakeResponses();
    testSplitterSplitChunks();
    testSplitterManyLinesPerChunk();
    testSplitterOverLongLineRecovers();
    testSplitterLimitBoundary();
    testV2CommandTable();
    testDatagramTrailingLineEnd();
    testDatagramTooLong();
    testDatagramCommandChecks();
    testEncodeV2();
    std::puts("protocol_test: all passed");
}
