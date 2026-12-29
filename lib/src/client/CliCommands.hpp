#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

enum class CliCommandType {
    Empty, // blank line
    Mute,
    Unmute,
    Deaf,
    Undeaf,
    TalkClient,
    TalkGroup,
    Stop,
    Alarm,
    Volume,
    Gain,
    Status,
    Help,
    Quit,
};

// One parsed stdin line.
struct CliCommand {
    CliCommandType type = CliCommandType::Empty;
    std::optional<std::string> groupId; // mute, unmute, deaf, undeaf: empty = all groups
    std::string targetId;               // talk: the client or group id; alarm: the client id
    bool isExclusive = false;           // talk only
    std::uint32_t number = 0;           // alarm seconds, volume or gain percent
};

// The command, or the reason the line is not one.
struct CliParseResult {
    std::optional<CliCommand> command;
    std::string error;
};

// Splits one line on spaces and checks the arguments of the command.
CliParseResult parseCliCommand(std::string_view line);

// The list of commands for the user.
std::string getCliHelpText();
