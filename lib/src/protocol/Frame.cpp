#include "protocol/Frame.hpp"

#include <array>
#include <cassert>
#include <unordered_set>

namespace protocol {

namespace {

constexpr std::array<CommandInfo, 15> kCommands = {{
    {"ERROR", 0, 0, Direction::Both},
    {"REGISTER", 1, 1, Direction::ClientToServer},
    {"PING", 1, 2, Direction::ClientToServer},
    {"BYE", 1, 3, Direction::Both},
    {"SET-VOLUME", 2, 1, Direction::ServerToClient},
    {"SET-GAIN", 2, 2, Direction::ServerToClient},
    {"MUTE", 2, 5, Direction::Both},
    {"UNMUTE", 2, 6, Direction::Both},
    {"DEAF", 2, 7, Direction::Both},
    {"UNDEAF", 2, 8, Direction::Both},
    {"CONF-CHG", 3, 1, Direction::ServerToClient},
    {"RELOAD", 3, 2, Direction::ClientToServer},
    {"SEND-TO", 4, 1, Direction::ClientToServer},
    {"SEND-STOP", 4, 2, Direction::ClientToServer},
    {"ALARM", 4, 3, Direction::Both},
}};

constexpr std::array<CommandInfoV2, 17> kCommandsV2 = {{
    {"ERROR", 0, 0, Direction::Both, false, Delivery::Once},
    {"REGISTER", 1, 1, Direction::ClientToServer, false, Delivery::Resend},
    {"PING", 1, 2, Direction::ClientToServer, true, Delivery::Once},
    {"BYE", 1, 3, Direction::Both, true, Delivery::Resend},
    {"JOIN", 2, 1, Direction::Both, true, Delivery::State},
    {"LEAVE", 2, 2, Direction::Both, true, Delivery::State},
    {"TALK", 2, 3, Direction::Both, true, Delivery::State},
    {"TALK-STOP", 2, 4, Direction::Both, true, Delivery::State},
    {"SET-LISTEN-VOLUME", 2, 5, Direction::Both, true, Delivery::State},
    {"TALKERS", 2, 6, Direction::ServerToClient, false, Delivery::Latest},
    {"CONF-CHG", 3, 1, Direction::ServerToClient, false, Delivery::Latest},
    {"RELOAD", 3, 2, Direction::ClientToServer, false, Delivery::Resend},
    {"ADD-KEY", 3, 3, Direction::ClientToServer, true, Delivery::Resend},
    {"REMOVE-KEY", 3, 4, Direction::ClientToServer, true, Delivery::Resend},
    {"SET-VOLUME", 4, 1, Direction::ServerToClient, false, Delivery::Resend},
    {"SET-GAIN", 4, 2, Direction::ServerToClient, false, Delivery::Resend},
    {"ALARM", 4, 3, Direction::Both, true, Delivery::Resend},
}};

constexpr std::string_view kPrefixStart = "RAPTOR:";

bool isAcceptedFromDirection(Direction direction, Side sender) {
    if (direction == Direction::Both) return true;
    return direction == (sender == Side::Client ? Direction::ClientToServer : Direction::ServerToClient);
}

// The command name a protocol version lists for a class/id pair.
using NameLookup = std::optional<std::string_view> (*)(std::uint32_t commandClass, std::uint32_t commandId);

std::optional<std::string_view> findNameV1(std::uint32_t commandClass, std::uint32_t commandId) {
    const CommandInfo* info = findCommand(commandClass, commandId);
    if (info == nullptr) return std::nullopt;
    return info->command;
}

std::optional<std::string_view> findNameV2(std::uint32_t commandClass, std::uint32_t commandId) {
    const CommandInfoV2* info = findCommandV2(commandClass, commandId);
    if (info == nullptr) return std::nullopt;
    return info->command;
}

// What differs between the v1 line and the v2 datagram grammar.
struct DecodeRules {
    std::uint32_t version;
    std::size_t maxBytes;
    bool isCrLfStripped;
    NameLookup findName;
};

DecodeResult makeFailure(std::uint32_t errorCode, std::string message, std::uint32_t frameId = 0) {
    DecodeResult result;
    DecodeError error;
    error.code = errorCode;
    error.message = std::move(message);
    error.frameId = frameId;
    result.error = std::move(error);
    return result;
}

// A number per the grammar: no sign, no leading zeros, fits uint32.
std::optional<std::uint32_t> parseNumber(std::string_view text) {
    if (text.empty() || text.size() > 10) return std::nullopt;
    if (text.size() > 1 && text[0] == '0') return std::nullopt;
    std::uint64_t number = 0;
    for (char digit : text) {
        if (digit < '0' || digit > '9') return std::nullopt;
        number = number * 10 + static_cast<std::uint64_t>(digit - '0');
    }
    if (number > 0xFFFFFFFFu) return std::nullopt;
    return static_cast<std::uint32_t>(number);
}

bool isCommandWord(std::string_view word) {
    if (word.empty() || word[0] < 'A' || word[0] > 'Z') return false;
    for (char letter : word) {
        bool isUpper = letter >= 'A' && letter <= 'Z';
        bool isDigit = letter >= '0' && letter <= '9';
        if (!isUpper && !isDigit) return false;
    }
    return true;
}

std::vector<std::string_view> splitText(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        std::size_t end = text.find(separator, start);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
}

struct ParsedName {
    std::string command;
    std::uint32_t commandClass = 0;
    std::uint32_t commandId = 0;
    std::uint32_t argc = 0;
};

// Splits NAME-class-id-argc from the right.
std::optional<ParsedName> parseName(std::string_view name) {
    std::vector<std::string_view> parts = splitText(name, '-');
    if (parts.size() < 4) return std::nullopt;
    std::size_t commandPartCount = parts.size() - 3;
    std::optional<std::uint32_t> commandClass = parseNumber(parts[commandPartCount]);
    std::optional<std::uint32_t> commandId = parseNumber(parts[commandPartCount + 1]);
    std::optional<std::uint32_t> argc = parseNumber(parts[commandPartCount + 2]);
    if (!commandClass || !commandId || !argc) return std::nullopt;
    ParsedName parsedName;
    for (std::size_t index = 0; index < commandPartCount; ++index) {
        if (!isCommandWord(parts[index])) return std::nullopt;
        if (index > 0) parsedName.command += '-';
        parsedName.command += parts[index];
    }
    parsedName.commandClass = *commandClass;
    parsedName.commandId = *commandId;
    parsedName.argc = *argc;
    return parsedName;
}

} // namespace

bool isValidUtf8(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        auto lead = static_cast<unsigned char>(text[index]);
        std::size_t extraBytes = 0;
        std::uint32_t codePoint = 0;
        std::uint32_t minCodePoint = 0;
        if (lead < 0x80) {
            ++index;
            continue;
        } else if (lead >= 0xC2 && lead <= 0xDF) {
            extraBytes = 1;
            codePoint = lead & 0x1Fu;
            minCodePoint = 0x80;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            extraBytes = 2;
            codePoint = lead & 0x0Fu;
            minCodePoint = 0x800;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            extraBytes = 3;
            codePoint = lead & 0x07u;
            minCodePoint = 0x10000;
        } else {
            return false;
        }
        if (index + extraBytes >= text.size()) return false;
        for (std::size_t offset = 1; offset <= extraBytes; ++offset) {
            auto follow = static_cast<unsigned char>(text[index + offset]);
            if ((follow & 0xC0) != 0x80) return false;
            codePoint = (codePoint << 6) | (follow & 0x3Fu);
        }
        if (codePoint < minCodePoint || codePoint > 0x10FFFF) return false;
        if (codePoint >= 0xD800 && codePoint <= 0xDFFF) return false;
        index += extraBytes + 1;
    }
    return true;
}


const std::string* Frame::getArg(std::string_view key) const {
    for (const auto& arg : args) {
        if (arg.first == key) return &arg.second;
    }
    return nullptr;
}

bool CommandInfo::isAcceptedFrom(Side sender) const {
    return isAcceptedFromDirection(direction, sender);
}

bool CommandInfoV2::isAcceptedFrom(Side sender) const {
    return isAcceptedFromDirection(direction, sender);
}

const CommandInfoV2* findCommandV2(std::uint32_t commandClass, std::uint32_t commandId) {
    for (const CommandInfoV2& info : kCommandsV2) {
        if (info.commandClass == commandClass && info.commandId == commandId) return &info;
    }
    return nullptr;
}

const CommandInfo* findCommand(std::uint32_t commandClass, std::uint32_t commandId) {
    for (const CommandInfo& info : kCommands) {
        if (info.commandClass == commandClass && info.commandId == commandId) return &info;
    }
    return nullptr;
}

std::string escapeValue(std::string_view value) {
    std::string escapedText;
    escapedText.reserve(value.size());
    for (char letter : value) {
        switch (letter) {
        case '\\': escapedText += "\\\\"; break;
        case '|': escapedText += "\\p"; break;
        case '~': escapedText += "\\w"; break;
        case ':': escapedText += "\\c"; break;
        case '\n': escapedText += "\\n"; break;
        case '\r': escapedText += "\\r"; break;
        default: escapedText += letter;
        }
    }
    return escapedText;
}

std::optional<std::string> unescapeValue(std::string_view escapedValue) {
    std::string value;
    value.reserve(escapedValue.size());
    for (std::size_t index = 0; index < escapedValue.size(); ++index) {
        char letter = escapedValue[index];
        if (letter != '\\') {
            value += letter;
            continue;
        }
        if (++index == escapedValue.size()) return std::nullopt;
        switch (escapedValue[index]) {
        case '\\': value += '\\'; break;
        case 'p': value += '|'; break;
        case 'w': value += '~'; break;
        case 'c': value += ':'; break;
        case 'n': value += '\n'; break;
        case 'r': value += '\r'; break;
        default: return std::nullopt;
        }
    }
    return value;
}

bool isValidKey(std::string_view key) {
    if (key.empty()) return false;
    for (char letter : key) {
        bool isAlpha = (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z');
        bool isDigit = letter >= '0' && letter <= '9';
        if (!isAlpha && !isDigit && letter != '.' && letter != '_' && letter != '-') return false;
    }
    return true;
}

// Every arg key must pass isValidKey.
std::string encode(const Frame& frame) {
    std::string line = "RAPTOR:" + std::to_string(frame.version) + ":" + std::to_string(frame.frameId) + "|";
    if (frame.responseCode) line += std::to_string(*frame.responseCode) + "~";
    line += frame.command + "-" + std::to_string(frame.commandClass) + "-" + std::to_string(frame.commandId) + "-" +
            std::to_string(frame.args.size());
    for (const auto& arg : frame.args) {
        assert(isValidKey(arg.first));
        line += "~" + arg.first + ":" + escapeValue(arg.second);
    }
    line += '\n';
    return line;
}

namespace {

DecodeResult decodeWithRules(std::string_view line, const DecodeRules& rules) {
    if (line.size() > rules.maxBytes) return makeFailure(code::kFrameTooLong, "frame too long");
    if (!line.empty() && line.back() == '\n') {
        line.remove_suffix(1);
        if (rules.isCrLfStripped && !line.empty() && line.back() == '\r') line.remove_suffix(1);
    }
    if (!isValidUtf8(line)) return makeFailure(code::kBadFrame, "invalid UTF-8");
    if (line.find('\r') != std::string_view::npos) return makeFailure(code::kBadFrame, "CR in frame");
    if (line.find('\n') != std::string_view::npos) return makeFailure(code::kBadFrame, "LF inside frame");

    if (line.substr(0, kPrefixStart.size()) != kPrefixStart) return makeFailure(code::kBadFrame, "missing prefix");
    std::size_t barPosition = line.find('|');
    if (barPosition == std::string_view::npos) return makeFailure(code::kBadFrame, "missing |");
    std::string_view prefixFields = line.substr(kPrefixStart.size(), barPosition - kPrefixStart.size());
    std::string_view body = line.substr(barPosition + 1);

    // A body is a response only if it starts with <digits>~.
    std::size_t firstTildePosition = body.find('~');
    bool isResponse = firstTildePosition != std::string_view::npos && firstTildePosition > 0;
    for (std::size_t index = 0; isResponse && index < firstTildePosition; ++index) {
        if (body[index] < '0' || body[index] > '9') isResponse = false;
    }

    std::uint32_t knownFrameId = 0;
    std::optional<ParsedCommand> parsedCommand;
    auto fail = [&](std::uint32_t errorCode, std::string message) {
        DecodeResult result = makeFailure(errorCode, std::move(message), knownFrameId);
        result.error->parsedCommand = parsedCommand;
        result.error->isFromResponse = isResponse;
        return result;
    };

    if (body.find('|') != std::string_view::npos) return fail(code::kBadFrame, "extra |");

    std::size_t colonPosition = prefixFields.find(':');
    if (colonPosition == std::string_view::npos) return fail(code::kBadFrame, "bad prefix");
    std::optional<std::uint32_t> version = parseNumber(prefixFields.substr(0, colonPosition));
    std::optional<std::uint32_t> frameId = parseNumber(prefixFields.substr(colonPosition + 1));
    if (!version) return fail(code::kBadFrame, "bad version");
    if (!frameId) return fail(code::kBadFrame, "bad frame id");
    knownFrameId = *frameId;

    Frame frame;
    frame.version = *version;
    frame.frameId = *frameId;

    std::vector<std::string_view> tokens = splitText(body, '~');
    std::size_t nameIndex = 0;
    if (isResponse) {
        std::optional<std::uint32_t> responseCode = parseNumber(tokens[0]);
        if (!responseCode) return fail(code::kBadFrame, "bad response");
        frame.responseCode = responseCode;
        nameIndex = 1;
    }

    std::optional<ParsedName> parsedName = parseName(tokens[nameIndex]);
    if (parsedName) parsedCommand = ParsedCommand{parsedName->command, parsedName->commandClass, parsedName->commandId};
    if (!isResponse && *version != rules.version) return fail(code::kVersionNotSupported, "version " + std::to_string(*version) + " not supported");
    if (!parsedName) return fail(code::kBadFrame, "bad name");
    frame.command = parsedName->command;
    frame.commandClass = parsedName->commandClass;
    frame.commandId = parsedName->commandId;

    std::unordered_set<std::string_view> seenKeys;
    for (std::size_t index = nameIndex + 1; index < tokens.size(); ++index) {
        std::string_view token = tokens[index];
        std::size_t separatorPosition = token.find(':');
        if (separatorPosition == std::string_view::npos || token.find(':', separatorPosition + 1) != std::string_view::npos) {
            return fail(code::kBadFrame, "bad arg");
        }
        std::string_view key = token.substr(0, separatorPosition);
        if (!isValidKey(key)) return fail(code::kBadFrame, "bad arg name");
        if (!seenKeys.insert(key).second) return fail(code::kBadFrame, "duplicate arg " + std::string(key));
        std::optional<std::string> value = unescapeValue(token.substr(separatorPosition + 1));
        if (!value) return fail(code::kBadFrame, "bad escape");
        frame.args.emplace_back(std::string(key), std::move(*value));
    }
    if (frame.args.size() != parsedName->argc) {
        return fail(code::kBadFrame, "argc " + std::to_string(parsedName->argc) + " but " + std::to_string(frame.args.size()) + " args");
    }

    if (!isResponse) {
        std::optional<std::string_view> knownName = rules.findName(frame.commandClass, frame.commandId);
        if (!knownName || frame.commandClass == 0) return fail(code::kUnknownCommand, "unknown command");
        if (*knownName != frame.command) return fail(code::kBadFrame, "name does not match class and id");
    }

    DecodeResult result;
    result.frame = std::move(frame);
    return result;
}

} // namespace

DecodeResult decode(std::string_view line) {
    return decodeWithRules(line, DecodeRules{kProtocolVersion, kMaxFrameBytes, false, findNameV1});
}

bool hasRaptorPrefix(std::string_view bytes) {
    return bytes.substr(0, kPrefixStart.size()) == kPrefixStart;
}

DecodeResult decodeDatagram(std::string_view datagram) {
    return decodeWithRules(datagram, DecodeRules{kProtocolVersionV2, kMaxDatagramBytes, true, findNameV2});
}

std::string encodeV2(Frame frame) {
    frame.version = kProtocolVersionV2;
    std::string text = encode(frame);
    text.pop_back();
    return text;
}

Frame makeErrorResponseV2(const DecodeError& error) {
    Frame response = makeErrorResponse(error);
    response.version = kProtocolVersionV2;
    for (auto& arg : response.args) {
        if (arg.first == "versions") arg.second = std::to_string(kProtocolVersionV2);
    }
    return response;
}

Frame makeResponse(const Frame& request, std::uint32_t responseCode) {
    Frame response;
    response.frameId = request.frameId;
    response.responseCode = responseCode;
    response.command = request.command;
    response.commandClass = request.commandClass;
    response.commandId = request.commandId;
    return response;
}

Frame makeErrorResponse(const DecodeError& error) {
    Frame response;
    if (!error.parsedCommand) {
        response = makeErrorResponse(error.frameId, error.code, error.message);
        if (error.code == code::kVersionNotSupported) response.args.emplace_back("versions", std::to_string(kProtocolVersion));
        return response;
    }
    response.frameId = error.frameId;
    response.responseCode = error.code;
    response.command = error.parsedCommand->command;
    response.commandClass = error.parsedCommand->commandClass;
    response.commandId = error.parsedCommand->commandId;
    response.args.emplace_back("error", error.message);
    if (error.code == code::kVersionNotSupported) response.args.emplace_back("versions", std::to_string(kProtocolVersion));
    return response;
}

Frame makeErrorResponse(std::uint32_t frameId, std::uint32_t responseCode, std::string_view message) {
    Frame response;
    response.frameId = frameId;
    response.responseCode = responseCode;
    response.command = "ERROR";
    response.args.emplace_back("error", std::string(message));
    return response;
}

std::vector<LineSplitter::Line> LineSplitter::feed(std::string_view bytes) {
    std::vector<Line> completedLines;
    for (char letter : bytes) {
        if (letter == '\n') {
            if (isDiscarding_) {
                isDiscarding_ = false;
            } else {
                completedLines.push_back(Line{std::move(partialLine_), false});
            }
            partialLine_.clear();
            continue;
        }
        if (isDiscarding_) continue;
        // The LF counts toward the limit.
        if (partialLine_.size() + 1 >= kMaxFrameBytes) {
            completedLines.push_back(Line{std::string(), true});
            partialLine_.clear();
            isDiscarding_ = true;
            continue;
        }
        partialLine_ += letter;
    }
    return completedLines;
}

} // namespace protocol
