#include "client/CliCommands.hpp"

#include "client/ClientEffectiveConfig.hpp"

#include <vector>

namespace {

constexpr std::uint32_t kMaxPercent = 200;

std::vector<std::string_view> splitWords(std::string_view line) {
    std::vector<std::string_view> words;
    std::size_t position = 0;
    while (position < line.size()) {
        if (line[position] == ' ' || line[position] == '\t' || line[position] == '\r') {
            ++position;
            continue;
        }
        const std::size_t end = line.find_first_of(" \t\r", position);
        const std::size_t wordEnd = end == std::string_view::npos ? line.size() : end;
        words.push_back(line.substr(position, wordEnd - position));
        position = wordEnd;
    }
    return words;
}

CliParseResult makeError(std::string message) {
    return {std::nullopt, std::move(message)};
}

CliParseResult makeOk(CliCommand command) {
    return {std::move(command), {}};
}

// A command without arguments.
CliParseResult parseBare(CliCommandType type, const std::vector<std::string_view>& words) {
    if (words.size() != 1) return makeError(std::string{words[0]} + " takes no arguments");
    return makeOk({.type = type});
}

// A command with an optional group id.
CliParseResult parseGroupState(CliCommandType type, const std::vector<std::string_view>& words) {
    if (words.size() > 2) return makeError(std::string{words[0]} + " takes at most a group id");
    CliCommand command{.type = type};
    if (words.size() == 2) command.groupId = std::string{words[1]};
    return makeOk(std::move(command));
}

CliParseResult parseTalk(const std::vector<std::string_view>& words) {
    if (words.size() < 3 || words.size() > 4) return makeError("usage: talk client|group <id> [exclusive]");
    if (words[1] != "client" && words[1] != "group") return makeError("talk needs client or group");
    CliCommand command{.type = words[1] == "client" ? CliCommandType::TalkClient : CliCommandType::TalkGroup};
    command.targetId = std::string{words[2]};
    if (words.size() == 4) {
        if (words[3] != "exclusive") return makeError("talk: the last word must be exclusive");
        command.isExclusive = true;
    }
    return makeOk(std::move(command));
}

CliParseResult parseAlarm(const std::vector<std::string_view>& words) {
    if (words.size() != 3) return makeError("usage: alarm <clientId> <seconds>");
    const auto seconds = parseUint(words[2]);
    if (!seconds) return makeError("alarm: seconds must be a whole number");
    return makeOk({.type = CliCommandType::Alarm, .targetId = std::string{words[1]}, .number = *seconds});
}

CliParseResult parseLevel(CliCommandType type, const std::vector<std::string_view>& words) {
    if (words.size() != 2) return makeError("usage: " + std::string{words[0]} + " <0..200>");
    const auto percent = parseUint(words[1]);
    if (!percent || *percent > kMaxPercent) return makeError(std::string{words[0]} + " must be 0..200");
    return makeOk({.type = type, .number = *percent});
}

} // namespace

CliParseResult parseCliCommand(std::string_view line) {
    const std::vector<std::string_view> words = splitWords(line);
    if (words.empty()) return makeOk({});
    const std::string_view name = words[0];
    if (name == "mute") return parseGroupState(CliCommandType::Mute, words);
    if (name == "unmute") return parseGroupState(CliCommandType::Unmute, words);
    if (name == "deaf") return parseGroupState(CliCommandType::Deaf, words);
    if (name == "undeaf") return parseGroupState(CliCommandType::Undeaf, words);
    if (name == "talk") return parseTalk(words);
    if (name == "stop") return parseBare(CliCommandType::Stop, words);
    if (name == "alarm") return parseAlarm(words);
    if (name == "volume") return parseLevel(CliCommandType::Volume, words);
    if (name == "gain") return parseLevel(CliCommandType::Gain, words);
    if (name == "status") return parseBare(CliCommandType::Status, words);
    if (name == "help") return parseBare(CliCommandType::Help, words);
    if (name == "quit") return parseBare(CliCommandType::Quit, words);
    return makeError("unknown command: " + std::string{name});
}

std::string getCliHelpText() {
    return "commands:\n"
           "  mute|unmute|deaf|undeaf [groupId]   one group, or all without an id\n"
           "  talk client <clientId> [exclusive]  talk to one client\n"
           "  talk group <groupId> [exclusive]    talk to one group\n"
           "  stop                                stop talking\n"
           "  alarm <clientId> <seconds>          ring another client\n"
           "  volume <0..200>                     speaker level in percent\n"
           "  gain <0..200>                       mic level in percent\n"
           "  status                              connection, groups, talk state, jitter\n"
           "  help                                this list\n"
           "  quit                                leave\n";
}
