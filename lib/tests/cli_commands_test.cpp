// parseCliCommand: every command form and bad input.

#include "check.hpp"
#include "client/CliCommands.hpp"

namespace {

CliCommand parseOk(std::string_view line) {
    const CliParseResult result = parseCliCommand(line);
    CHECK(result.command.has_value());
    return *result.command;
}

void parseBad(std::string_view line) {
    const CliParseResult result = parseCliCommand(line);
    CHECK(!result.command.has_value());
    CHECK(!result.error.empty());
}

void parsesStateCommands() {
    CHECK(parseOk("mute").type == CliCommandType::Mute);
    CHECK(!parseOk("mute").groupId.has_value());
    CHECK(parseOk("mute stage").groupId == "stage");
    CHECK(parseOk("unmute stage").type == CliCommandType::Unmute);
    CHECK(parseOk("deaf").type == CliCommandType::Deaf);
    CHECK(parseOk("undeaf g1").type == CliCommandType::Undeaf);
    CHECK(parseOk("  mute   stage  ").groupId == "stage");
    parseBad("mute a b");
}

void parsesTalkCommands() {
    CliCommand client = parseOk("talk client abc");
    CHECK(client.type == CliCommandType::TalkClient);
    CHECK(client.targetId == "abc" && !client.isExclusive);
    CHECK(parseOk("talk client abc exclusive").isExclusive);
    CliCommand group = parseOk("talk group stage exclusive");
    CHECK(group.type == CliCommandType::TalkGroup);
    CHECK(group.targetId == "stage" && group.isExclusive);
    CHECK(!parseOk("talk group stage").isExclusive);
    CHECK(parseOk("stop").type == CliCommandType::Stop);
    parseBad("talk");
    parseBad("talk client");
    parseBad("talk room x");
    parseBad("talk group g loud");
    parseBad("talk group g exclusive more");
    parseBad("stop now");
}

void parsesAlarmAndLevels() {
    CliCommand alarm = parseOk("alarm abc 5");
    CHECK(alarm.type == CliCommandType::Alarm && alarm.targetId == "abc" && alarm.number == 5);
    parseBad("alarm abc");
    parseBad("alarm abc x");
    parseBad("alarm abc -1");
    parseBad("alarm abc 5 6");
    CHECK(parseOk("volume 0").number == 0);
    CHECK(parseOk("volume 200").type == CliCommandType::Volume);
    CHECK(parseOk("gain 150").number == 150);
    CHECK(parseOk("gain 150").type == CliCommandType::Gain);
    parseBad("volume 201");
    parseBad("gain 201");
    parseBad("volume");
    parseBad("gain loud");
    parseBad("volume 5 5");
}

void parsesMiscCommands() {
    CHECK(parseOk("status").type == CliCommandType::Status);
    CHECK(parseOk("help").type == CliCommandType::Help);
    parseBad("help me");
    CHECK(getCliHelpText().find("help") != std::string::npos);
    CHECK(parseOk("quit").type == CliCommandType::Quit);
    CHECK(parseOk("").type == CliCommandType::Empty);
    CHECK(parseOk("   ").type == CliCommandType::Empty);
    parseBad("dance");
    parseBad("status now");
    CHECK(getCliHelpText().find("talk") != std::string::npos);
}

} // namespace

int main() {
    parsesStateCommands();
    parsesTalkCommands();
    parsesAlarmAndLevels();
    parsesMiscCommands();
    return 0;
}
