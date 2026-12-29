#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace protocol {

constexpr std::size_t kMaxFrameBytes = 65536;
constexpr std::uint32_t kProtocolVersion = 1;

// Response codes from the spec.
namespace code {
constexpr std::uint32_t kOk = 0;
constexpr std::uint32_t kBadFrame = 400;
constexpr std::uint32_t kForbidden = 403;
constexpr std::uint32_t kNotFound = 404;
constexpr std::uint32_t kFrameTooLong = 413;
constexpr std::uint32_t kTargetOffline = 480;
constexpr std::uint32_t kInternalError = 500;
constexpr std::uint32_t kUnknownCommand = 501;
constexpr std::uint32_t kVersionNotSupported = 505;
} // namespace code

// One frame; argc is not stored, it is the number of args.
struct Frame {
    std::uint32_t version = kProtocolVersion;
    std::uint32_t frameId = 0;
    std::optional<std::uint32_t> responseCode; // empty for a request
    std::string command;
    std::uint32_t commandClass = 0;
    std::uint32_t commandId = 0;
    std::vector<std::pair<std::string, std::string>> args;

    bool isResponse() const { return responseCode.has_value(); }
    // The value of the first arg with this key, if present.
    const std::string* getArg(std::string_view key) const;
};

// The command name, class and id of a frame whose name parsed.
struct ParsedCommand {
    std::string command;
    std::uint32_t commandClass = 0;
    std::uint32_t commandId = 0;
};

// A decode failure: the response code to answer with, a message for `error:`,
// and the frame id if it could be read (else 0).
struct DecodeError {
    std::uint32_t code = code::kBadFrame;
    std::string message;
    std::uint32_t frameId = 0;
    std::optional<ParsedCommand> parsedCommand; // set once the name parsed
    bool isFromResponse = false;                // set once the frame is known to be a response

    // Requests are answered with makeErrorResponse; a bad response is only dropped and logged.
    bool isAnswerable() const { return !isFromResponse; }
};

struct DecodeResult {
    std::optional<Frame> frame;
    std::optional<DecodeError> error;
    bool isOk() const { return frame.has_value(); }
};

enum class Side { Client, Server };
enum class Direction { ClientToServer, ServerToClient, Both };

struct CommandInfo {
    std::string_view command;
    std::uint32_t commandClass;
    std::uint32_t commandId;
    Direction direction; // the direction of the request

    // True if a request of this command may be sent by this side.
    bool isAcceptedFrom(Side sender) const;
};

// The command listed for a class/id pair, or null if the pair is unknown.
const CommandInfo* findCommand(std::uint32_t commandClass, std::uint32_t commandId);

std::string escapeValue(std::string_view value);
// Nullopt if the value has an unknown or unterminated escape.
std::optional<std::string> unescapeValue(std::string_view escapedValue);
bool isValidKey(std::string_view key);

// The line for a frame, ending in LF.
std::string encode(const Frame& frame);
// Decodes one line; one trailing LF is optional.
DecodeResult decode(std::string_view line);

// Strict UTF-8: no overlongs, no surrogates, nothing above U+10FFFF.
bool isValidUtf8(std::string_view text);

// A response that repeats the request's command, class and id.
Frame makeResponse(const Frame& request, std::uint32_t responseCode);
// The response to a failed request decode; echoes the parsed command, else ERROR-0-0.
Frame makeErrorResponse(const DecodeError& error);
// An ERROR-0-0 response, for requests whose name could not be parsed.
Frame makeErrorResponse(std::uint32_t frameId, std::uint32_t responseCode, std::string_view message);

// Cuts a TCP byte stream into lines.
class LineSplitter {
public:
    struct Line {
        std::string text; // without the LF
        bool isTooLong = false;
    };

    // Returns the lines completed by these bytes. An over-long line is
    // reported once, as soon as it exceeds the limit; the rest is dropped up to the next LF.
    std::vector<Line> feed(std::string_view bytes);

private:
    std::string partialLine_;
    bool isDiscarding_ = false;
};

} // namespace protocol
