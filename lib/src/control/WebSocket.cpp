#include "control/WebSocket.hpp"

#include "protocol/Frame.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace websocket {

namespace {

constexpr std::string_view kAcceptGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::uint32_t rotateLeft(std::uint32_t value, int bitCount) {
    return (value << bitCount) | (value >> (32 - bitCount));
}

std::string toLower(std::string_view text) {
    std::string lowered(text);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return std::tolower(c); });
    return lowered;
}

std::string_view trimSpaces(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

// True if a comma separated header value holds the token, ignoring case.
bool hasToken(std::string_view headerValue, std::string_view token) {
    while (!headerValue.empty()) {
        std::size_t commaIndex = headerValue.find(',');
        std::string_view item = trimSpaces(headerValue.substr(0, commaIndex));
        if (toLower(item) == token) return true;
        if (commaIndex == std::string_view::npos) break;
        headerValue.remove_prefix(commaIndex + 1);
    }
    return false;
}

// True if a close frame payload is empty or a valid code with a UTF-8 reason.
bool isValidClosePayload(std::string_view payload) {
    if (payload.empty()) return true;
    if (payload.size() < 2) return false;
    std::uint16_t code = static_cast<std::uint16_t>((static_cast<unsigned char>(payload[0]) << 8) | static_cast<unsigned char>(payload[1]));
    bool isValidCode = (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1011) || (code >= 3000 && code <= 4999);
    return isValidCode && protocol::isValidUtf8(payload.substr(2));
}

// True if the text is base64 that decodes to exactly 16 bytes.
bool isValidClientKey(std::string_view key) {
    if (key.size() != 24 || key.substr(22) != "==") return false;
    for (std::size_t i = 0; i < 22; ++i) {
        if (!std::isalnum(static_cast<unsigned char>(key[i])) && key[i] != '+' && key[i] != '/') return false;
    }
    // The last data character carries 2 bits only, so its low 4 bits must be zero.
    constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    return (kAlphabet.find(key[21]) & 0x0F) == 0;
}

} // namespace

std::string computeSha1(std::string_view data) {
    std::uint32_t hashState[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string padded(data);
    padded.push_back(static_cast<char>(0x80));
    while (padded.size() % 64 != 56) padded.push_back('\0');
    std::uint64_t bitCount = static_cast<std::uint64_t>(data.size()) * 8;
    for (int shift = 56; shift >= 0; shift -= 8) padded.push_back(static_cast<char>((bitCount >> shift) & 0xFF));

    for (std::size_t blockStart = 0; blockStart < padded.size(); blockStart += 64) {
        std::array<std::uint32_t, 80> schedule{};
        for (int i = 0; i < 16; ++i) {
            const auto* bytes = reinterpret_cast<const unsigned char*>(padded.data() + blockStart + i * 4);
            schedule[i] = (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16) | (std::uint32_t(bytes[2]) << 8) | bytes[3];
        }
        for (int i = 16; i < 80; ++i) schedule[i] = rotateLeft(schedule[i - 3] ^ schedule[i - 8] ^ schedule[i - 14] ^ schedule[i - 16], 1);
        std::uint32_t a = hashState[0], b = hashState[1], c = hashState[2], d = hashState[3], e = hashState[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t mixed;
            std::uint32_t constant;
            if (i < 20) {
                mixed = (b & c) | (~b & d);
                constant = 0x5A827999;
            } else if (i < 40) {
                mixed = b ^ c ^ d;
                constant = 0x6ED9EBA1;
            } else if (i < 60) {
                mixed = (b & c) | (b & d) | (c & d);
                constant = 0x8F1BBCDC;
            } else {
                mixed = b ^ c ^ d;
                constant = 0xCA62C1D6;
            }
            std::uint32_t nextA = rotateLeft(a, 5) + mixed + e + constant + schedule[i];
            e = d;
            d = c;
            c = rotateLeft(b, 30);
            b = a;
            a = nextA;
        }
        hashState[0] += a;
        hashState[1] += b;
        hashState[2] += c;
        hashState[3] += d;
        hashState[4] += e;
    }
    std::string digest;
    for (std::uint32_t word : hashState) {
        for (int shift = 24; shift >= 0; shift -= 8) digest.push_back(static_cast<char>((word >> shift) & 0xFF));
    }
    return digest;
}

std::string encodeBase64(std::string_view data) {
    constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    for (std::size_t i = 0; i < data.size(); i += 3) {
        std::uint32_t group = std::uint32_t(static_cast<unsigned char>(data[i])) << 16;
        if (i + 1 < data.size()) group |= std::uint32_t(static_cast<unsigned char>(data[i + 1])) << 8;
        if (i + 2 < data.size()) group |= static_cast<unsigned char>(data[i + 2]);
        encoded.push_back(kAlphabet[(group >> 18) & 63]);
        encoded.push_back(kAlphabet[(group >> 12) & 63]);
        encoded.push_back(i + 1 < data.size() ? kAlphabet[(group >> 6) & 63] : '=');
        encoded.push_back(i + 2 < data.size() ? kAlphabet[group & 63] : '=');
    }
    return encoded;
}

std::string computeAcceptKey(std::string_view clientKey) {
    return encodeBase64(computeSha1(std::string(clientKey) + std::string(kAcceptGuid)));
}

UpgradeRequest parseUpgradeRequest(std::string_view bytes, std::string_view path) {
    UpgradeRequest request;
    std::size_t headerEnd = bytes.find("\r\n\r\n");
    if (headerEnd == std::string_view::npos) {
        if (bytes.size() > kMaxHeaderBytes) request.status = UpgradeRequest::Status::BadRequest;
        return request;
    }
    request.headerBytes = headerEnd + 4;
    if (request.headerBytes > kMaxHeaderBytes) {
        request.status = UpgradeRequest::Status::BadRequest;
        return request;
    }
    request.status = UpgradeRequest::Status::BadRequest;

    std::string_view headerBlock = bytes.substr(0, headerEnd);
    std::size_t lineEnd = headerBlock.find("\r\n");
    std::string_view requestLine = headerBlock.substr(0, lineEnd);
    std::size_t firstSpace = requestLine.find(' ');
    std::size_t secondSpace = firstSpace == std::string_view::npos ? firstSpace : requestLine.find(' ', firstSpace + 1);
    if (secondSpace == std::string_view::npos) return request;
    std::string_view method = requestLine.substr(0, firstSpace);
    std::string_view target = requestLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
    std::string_view httpVersion = requestLine.substr(secondSpace + 1);
    std::string_view targetPath = target.substr(0, target.find('?'));
    if (targetPath != path) {
        request.status = UpgradeRequest::Status::NotFound;
        return request;
    }
    if (method != "GET" || httpVersion != "HTTP/1.1") return request;

    bool hasHost = false;
    bool hasUpgrade = false;
    bool hasConnection = false;
    bool hasVersionHeader = false;
    bool isVersionSupported = false;
    bool hasKeyHeader = false;
    bool isDuplicate = false;
    std::string clientKey;
    std::string origin;
    std::string_view remaining = lineEnd == std::string_view::npos ? std::string_view() : headerBlock.substr(lineEnd + 2);
    while (!remaining.empty()) {
        std::size_t nextEnd = remaining.find("\r\n");
        std::string_view headerLine = remaining.substr(0, nextEnd);
        remaining = nextEnd == std::string_view::npos ? std::string_view() : remaining.substr(nextEnd + 2);
        std::size_t colonIndex = headerLine.find(':');
        if (colonIndex == std::string_view::npos) return request;
        std::string headerName = toLower(trimSpaces(headerLine.substr(0, colonIndex)));
        std::string_view headerValue = trimSpaces(headerLine.substr(colonIndex + 1));
        if (headerName == "host") hasHost = !headerValue.empty();
        else if (headerName == "upgrade") hasUpgrade = hasUpgrade || hasToken(headerValue, "websocket");
        else if (headerName == "connection") hasConnection = hasConnection || hasToken(headerValue, "upgrade");
        else if (headerName == "sec-websocket-version") {
            isDuplicate = isDuplicate || hasVersionHeader;
            hasVersionHeader = true;
            isVersionSupported = headerValue == "13";
        } else if (headerName == "origin") {
            origin = std::string(headerValue);
        } else if (headerName == "sec-websocket-key") {
            isDuplicate = isDuplicate || hasKeyHeader;
            hasKeyHeader = true;
            clientKey = std::string(headerValue);
        }
    }
    if (!hasHost || !hasUpgrade || !hasConnection || !hasVersionHeader || isDuplicate) return request;
    if (!isVersionSupported) {
        request.status = UpgradeRequest::Status::UnsupportedVersion;
        return request;
    }
    if (!isValidClientKey(clientKey)) return request;
    request.status = UpgradeRequest::Status::Ok;
    request.clientKey = std::move(clientKey);
    request.origin = std::move(origin);
    return request;
}

std::string buildUpgradeResponse(std::string_view clientKey) {
    return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
           computeAcceptKey(clientKey) + "\r\n\r\n";
}

std::string buildHttpError(int statusCode) {
    std::string reason = statusCode == 404 ? "Not Found" : statusCode == 426 ? "Upgrade Required" : "Bad Request";
    std::string extraHeader = statusCode == 426 ? "Sec-WebSocket-Version: 13\r\n" : "";
    return "HTTP/1.1 " + std::to_string(statusCode) + " " + reason + "\r\n" + extraHeader + "Content-Length: 0\r\nConnection: close\r\n\r\n";
}

bool FrameParser::setError(std::uint16_t code) {
    errorCode_ = code;
    buffered_.clear();
    return false;
}

std::vector<Message> FrameParser::feed(std::string_view bytes) {
    std::vector<Message> messages;
    if (errorCode_ != 0) return messages;
    buffered_.append(bytes);
    while (errorCode_ == 0) {
        if (buffered_.size() < 2) break;
        const auto* header = reinterpret_cast<const unsigned char*>(buffered_.data());
        bool isFinal = (header[0] & 0x80) != 0;
        std::uint8_t frameOpcode = header[0] & 0x0F;
        bool isMasked = (header[1] & 0x80) != 0;
        std::uint64_t payloadLength = header[1] & 0x7F;
        std::size_t headerLength = 2;
        if (payloadLength == 126) {
            if (buffered_.size() < 4) break;
            payloadLength = (std::uint64_t(header[2]) << 8) | header[3];
            headerLength = 4;
        } else if (payloadLength == 127) {
            if (buffered_.size() < 10) break;
            payloadLength = 0;
            for (int i = 0; i < 8; ++i) payloadLength = (payloadLength << 8) | header[2 + i];
            headerLength = 10;
        }
        bool isControl = (frameOpcode & 0x8) != 0;
        if ((header[0] & 0x70) != 0 || !isMasked) {
            setError(closecode::kProtocolError);
            break;
        }
        if (isControl) {
            bool isKnownControl = frameOpcode == opcode::kClose || frameOpcode == opcode::kPing || frameOpcode == opcode::kPong;
            if (!isKnownControl || !isFinal || payloadLength > kMaxControlPayloadBytes) {
                setError(closecode::kProtocolError);
                break;
            }
        } else if (frameOpcode != opcode::kText && frameOpcode != opcode::kBinary && frameOpcode != opcode::kContinuation) {
            setError(closecode::kProtocolError);
            break;
        } else if (frameOpcode != opcode::kText || !isFinal) {
            setError(closecode::kUnsupportedData);
            break;
        } else if (payloadLength > maxMessageBytes_) {
            setError(closecode::kMessageTooBig);
            break;
        }
        std::size_t maskOffset = headerLength;
        std::size_t payloadOffset = maskOffset + 4;
        if (buffered_.size() < payloadOffset + payloadLength) break;
        Message message;
        message.opcode = frameOpcode;
        message.payload = buffered_.substr(payloadOffset, payloadLength);
        for (std::size_t i = 0; i < message.payload.size(); ++i) message.payload[i] ^= buffered_[maskOffset + (i % 4)];
        buffered_.erase(0, payloadOffset + payloadLength);
        if (frameOpcode == opcode::kClose && !isValidClosePayload(message.payload)) {
            setError(closecode::kProtocolError);
            break;
        }
        if (frameOpcode == opcode::kText && !protocol::isValidUtf8(message.payload)) {
            setError(closecode::kInvalidPayload);
            break;
        }
        messages.push_back(std::move(message));
    }
    return messages;
}

std::string buildFrame(std::uint8_t frameOpcode, std::string_view payload) {
    std::string frame;
    frame.push_back(static_cast<char>(0x80 | frameOpcode));
    if (payload.size() <= 125) {
        frame.push_back(static_cast<char>(payload.size()));
    } else if (payload.size() <= 0xFFFF) {
        frame.push_back(126);
        frame.push_back(static_cast<char>(payload.size() >> 8));
        frame.push_back(static_cast<char>(payload.size() & 0xFF));
    } else {
        frame.push_back(127);
        for (int shift = 56; shift >= 0; shift -= 8) frame.push_back(static_cast<char>((std::uint64_t(payload.size()) >> shift) & 0xFF));
    }
    frame.append(payload);
    return frame;
}

std::string buildCloseFrame(std::uint16_t code) {
    std::string payload{static_cast<char>(code >> 8), static_cast<char>(code & 0xFF)};
    return buildFrame(opcode::kClose, payload);
}

std::string makePrintable(std::string_view text, std::size_t maxLength) {
    std::string printableText(text.substr(0, maxLength));
    for (char& character : printableText) {
        unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte > 0x7E) character = '?';
    }
    return printableText;
}

} // namespace websocket
