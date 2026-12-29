#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// RFC 6455 pieces the control server needs: upgrade handshake and frames.
namespace websocket {

constexpr std::size_t kMaxHeaderBytes = 8192;
constexpr std::size_t kMaxMessageBytes = 65536;
constexpr std::size_t kMaxControlPayloadBytes = 125;

namespace opcode {
constexpr std::uint8_t kContinuation = 0x0;
constexpr std::uint8_t kText = 0x1;
constexpr std::uint8_t kBinary = 0x2;
constexpr std::uint8_t kClose = 0x8;
constexpr std::uint8_t kPing = 0x9;
constexpr std::uint8_t kPong = 0xA;
} // namespace opcode

namespace closecode {
constexpr std::uint16_t kNormal = 1000;
constexpr std::uint16_t kProtocolError = 1002;
constexpr std::uint16_t kUnsupportedData = 1003;
constexpr std::uint16_t kInvalidPayload = 1007;
constexpr std::uint16_t kMessageTooBig = 1009;
} // namespace closecode

// The 20 raw bytes of the SHA-1 digest.
std::string computeSha1(std::string_view data);
std::string encodeBase64(std::string_view data);
// The Sec-WebSocket-Accept value for a Sec-WebSocket-Key.
std::string computeAcceptKey(std::string_view clientKey);

struct UpgradeRequest {
    enum class Status { Incomplete, Ok, BadRequest, NotFound, UnsupportedVersion };

    Status status = Status::Incomplete;
    std::size_t headerBytes = 0; // bytes up to and including the blank line
    std::string clientKey;
    std::string origin; // the Origin header, empty if absent
};

// Parses an HTTP request header block; Incomplete until the blank line arrived.
UpgradeRequest parseUpgradeRequest(std::string_view bytes, std::string_view path);
std::string buildUpgradeResponse(std::string_view clientKey);
std::string buildHttpError(int statusCode);

// The text cut to maxLength with every non-printable byte replaced by '?'.
std::string makePrintable(std::string_view text, std::size_t maxLength);

struct Message {
    std::uint8_t opcode = opcode::kText;
    std::string payload;
};

// Cuts a client byte stream into whole messages.
class FrameParser {
public:
    explicit FrameParser(std::size_t maxMessageBytes = kMaxMessageBytes) : maxMessageBytes_(maxMessageBytes) {}

    // Returns the messages completed by these bytes; stops at the first error.
    std::vector<Message> feed(std::string_view bytes);
    // The close status to send, 0 while no error happened.
    std::uint16_t getErrorCode() const { return errorCode_; }

private:
    bool parseHeader();
    bool setError(std::uint16_t code);

    std::size_t maxMessageBytes_;
    std::string buffered_;
    std::uint16_t errorCode_ = 0;
};

// A single unfragmented server frame (unmasked).
std::string buildFrame(std::uint8_t frameOpcode, std::string_view payload);
std::string buildCloseFrame(std::uint16_t code);

} // namespace websocket
