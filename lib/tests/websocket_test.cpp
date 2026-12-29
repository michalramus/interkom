// WebSocket helpers: SHA-1, base64, upgrade parsing, frame parsing and building.

#include "check.hpp"
#include "control/WebSocket.hpp"

#include <iostream>
#include <string>
#include <utility>

namespace {

using namespace websocket;

std::string toHex(const std::string& bytes) {
    std::string hex;
    for (unsigned char byte : bytes) {
        hex.push_back("0123456789abcdef"[byte >> 4]);
        hex.push_back("0123456789abcdef"[byte & 15]);
    }
    return hex;
}

// A masked client frame with the given header flags.
std::string makeClientFrame(std::uint8_t firstByte, const std::string& payload, bool isMasked = true) {
    std::string frame;
    frame.push_back(static_cast<char>(firstByte));
    std::uint8_t maskBit = isMasked ? 0x80 : 0;
    if (payload.size() <= 125) {
        frame.push_back(static_cast<char>(maskBit | payload.size()));
    } else if (payload.size() <= 0xFFFF) {
        frame.push_back(static_cast<char>(maskBit | 126));
        frame.push_back(static_cast<char>(payload.size() >> 8));
        frame.push_back(static_cast<char>(payload.size() & 0xFF));
    } else {
        frame.push_back(static_cast<char>(maskBit | 127));
        for (int shift = 56; shift >= 0; shift -= 8) frame.push_back(static_cast<char>((std::uint64_t(payload.size()) >> shift) & 0xFF));
    }
    const char mask[4] = {0x12, 0x34, 0x56, 0x78};
    if (isMasked) frame.append(mask, 4);
    for (std::size_t i = 0; i < payload.size(); ++i) frame.push_back(isMasked ? static_cast<char>(payload[i] ^ mask[i % 4]) : payload[i]);
    return frame;
}

std::string makeTextFrame(const std::string& payload) { return makeClientFrame(0x81, payload); }

const std::string kGoodRequest =
    "GET /raptor HTTP/1.1\r\nHost: localhost:7000\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\n"
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";

void testSha1Vectors() {
    CHECK(toHex(computeSha1("abc")) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(toHex(computeSha1("")) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(toHex(computeSha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
}

void testBase64Vectors() {
    CHECK(encodeBase64("") == "");
    CHECK(encodeBase64("f") == "Zg==");
    CHECK(encodeBase64("fo") == "Zm8=");
    CHECK(encodeBase64("foo") == "Zm9v");
    CHECK(encodeBase64("foobar") == "Zm9vYmFy");
}

void testAcceptKeyVector() {
    CHECK(computeAcceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

void testUpgradeGood() {
    UpgradeRequest request = parseUpgradeRequest(kGoodRequest + "extra", "/raptor");
    CHECK(request.status == UpgradeRequest::Status::Ok);
    CHECK(request.headerBytes == kGoodRequest.size());
    CHECK(request.clientKey == "dGhlIHNhbXBsZSBub25jZQ==");
    std::string response = buildUpgradeResponse(request.clientKey);
    CHECK(response.rfind("HTTP/1.1 101 ", 0) == 0);
    CHECK(response.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != std::string::npos);
}

void testUpgradeHeadersAreCaseInsensitive() {
    std::string text =
        "GET /raptor HTTP/1.1\r\nhost: x\r\nUPGRADE: WebSocket\r\nconnection: upgrade\r\nsec-websocket-key: dGhlIHNhbXBsZSBub25jZQ==\r\nSEC-WEBSOCKET-VERSION: 13\r\n\r\n";
    CHECK(parseUpgradeRequest(text, "/raptor").status == UpgradeRequest::Status::Ok);
}

void testUpgradeIncomplete() {
    CHECK(parseUpgradeRequest(kGoodRequest.substr(0, kGoodRequest.size() - 2), "/raptor").status == UpgradeRequest::Status::Incomplete);
    CHECK(parseUpgradeRequest("GET /raptor HTTP/1.1\r\n" + std::string(9000, 'a'), "/raptor").status == UpgradeRequest::Status::BadRequest);
}

void testUpgradeBadRequests() {
    auto without = [](const std::string& headerName) {
        std::string text = kGoodRequest;
        std::size_t start = text.find(headerName);
        CHECK(start != std::string::npos);
        text.erase(start, text.find("\r\n", start) + 2 - start);
        return text;
    };
    for (const char* headerName : {"Host:", "Upgrade:", "Connection:", "Sec-WebSocket-Key:", "Sec-WebSocket-Version:"}) {
        CHECK(parseUpgradeRequest(without(headerName), "/raptor").status == UpgradeRequest::Status::BadRequest);
    }
    std::string wrongVersion = kGoodRequest;
    wrongVersion.replace(wrongVersion.find("Version: 13"), 11, "Version: 8");
    CHECK(parseUpgradeRequest(wrongVersion, "/raptor").status == UpgradeRequest::Status::UnsupportedVersion);
    std::string notUpgrade = kGoodRequest;
    notUpgrade.replace(notUpgrade.find("keep-alive, Upgrade"), 19, "keep-alive");
    CHECK(parseUpgradeRequest(notUpgrade, "/raptor").status == UpgradeRequest::Status::BadRequest);
    CHECK(parseUpgradeRequest("GET /raptor\r\nHost: x\r\n\r\n", "/raptor").status == UpgradeRequest::Status::BadRequest);
}

void testUpgradeKeyMustBeSixteenBytesOfBase64() {
    auto withKey = [](const std::string& key) {
        std::string text = kGoodRequest;
        text.replace(text.find("dGhlIHNhbXBsZSBub25jZQ=="), 24, key);
        return parseUpgradeRequest(text, "/raptor").status;
    };
    CHECK(withKey("dGhlIHNhbXBsZSBub25jZQ==") == UpgradeRequest::Status::Ok);
    CHECK(withKey("abc") == UpgradeRequest::Status::BadRequest);
    CHECK(withKey("dGhlIHNhbXBsZSBub25jZQ=") == UpgradeRequest::Status::BadRequest);
    CHECK(withKey("dGhlIHNhbXBsZSBub25j!Q==") == UpgradeRequest::Status::BadRequest);
    CHECK(withKey("dGhlIHNhbXBsZSBub25jZGVm") == UpgradeRequest::Status::BadRequest);
    CHECK(withKey("dGhlIHNhbXBsZSBub25jZR==") == UpgradeRequest::Status::BadRequest);
}

void testUpgradeDuplicateKeyOrVersionIsBadRequest() {
    std::string twoKeys = kGoodRequest;
    twoKeys.insert(twoKeys.size() - 2, "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n");
    CHECK(parseUpgradeRequest(twoKeys, "/raptor").status == UpgradeRequest::Status::BadRequest);
    std::string twoVersions = kGoodRequest;
    twoVersions.insert(twoVersions.size() - 2, "Sec-WebSocket-Version: 13\r\n");
    CHECK(parseUpgradeRequest(twoVersions, "/raptor").status == UpgradeRequest::Status::BadRequest);
}

void testUpgradeUnsupportedVersionReply() {
    std::string reply = buildHttpError(426);
    CHECK(reply.rfind("HTTP/1.1 426 Upgrade Required\r\n", 0) == 0);
    CHECK(reply.find("Sec-WebSocket-Version: 13\r\n") != std::string::npos);
}

void testUpgradeReportsOrigin() {
    CHECK(parseUpgradeRequest(kGoodRequest, "/raptor").origin.empty());
    std::string text = kGoodRequest;
    text.insert(text.size() - 2, "Origin: https://example.com\r\n");
    UpgradeRequest request = parseUpgradeRequest(text, "/raptor");
    CHECK(request.status == UpgradeRequest::Status::Ok);
    CHECK(request.origin == "https://example.com");
}

void testUpgradeTargetMayHaveQuery() {
    std::string text = kGoodRequest;
    text.replace(text.find("/raptor"), 7, "/raptor?token=1&a=b");
    CHECK(parseUpgradeRequest(text, "/raptor").status == UpgradeRequest::Status::Ok);
    text = kGoodRequest;
    text.replace(text.find("/raptor"), 7, "/raptorx");
    CHECK(parseUpgradeRequest(text, "/raptor").status == UpgradeRequest::Status::NotFound);
    text = kGoodRequest;
    text.replace(text.find("/raptor"), 7, "/raptor/?a=1");
    CHECK(parseUpgradeRequest(text, "/raptor").status == UpgradeRequest::Status::NotFound);
}

void testUpgradeWrongPathIsNotFound() {
    std::string text = kGoodRequest;
    text.replace(text.find("/raptor"), 7, "/other");
    CHECK(parseUpgradeRequest(text, "/raptor").status == UpgradeRequest::Status::NotFound);
    CHECK(buildHttpError(404).rfind("HTTP/1.1 404 ", 0) == 0);
    CHECK(buildHttpError(400).rfind("HTTP/1.1 400 ", 0) == 0);
}

void testParseMaskedText() {
    FrameParser parser;
    std::vector<Message> messages = parser.feed(makeTextFrame("hello"));
    CHECK(messages.size() == 1);
    CHECK(messages[0].opcode == opcode::kText);
    CHECK(messages[0].payload == "hello");
    CHECK(parser.getErrorCode() == 0);
}

void testParseLengths() {
    for (std::size_t length : {std::size_t(0), std::size_t(125), std::size_t(126), std::size_t(65535), std::size_t(65536)}) {
        FrameParser parser;
        std::vector<Message> messages = parser.feed(makeTextFrame(std::string(length, 'x')));
        CHECK(messages.size() == 1);
        CHECK(messages[0].payload.size() == length);
        CHECK(parser.getErrorCode() == 0);
    }
}

void testParseByteByByteAndBatched() {
    std::string stream = makeTextFrame("one") + makeTextFrame(std::string(300, 'y')) + makeClientFrame(0x89, "p");
    FrameParser parser;
    std::vector<Message> messages;
    for (char byte : stream) {
        for (Message& message : parser.feed(std::string_view(&byte, 1))) messages.push_back(std::move(message));
    }
    CHECK(messages.size() == 3);
    CHECK(messages[0].payload == "one");
    CHECK(messages[1].payload.size() == 300);
    CHECK(messages[2].opcode == opcode::kPing);
    FrameParser batchedParser;
    CHECK(batchedParser.feed(stream).size() == 3);
}

void testParseUnmaskedIsProtocolError() {
    FrameParser parser;
    CHECK(parser.feed(makeClientFrame(0x81, "hi", false)).empty());
    CHECK(parser.getErrorCode() == closecode::kProtocolError);
}

void testParseOversizedIsTooBig() {
    FrameParser parser;
    std::string frame = makeTextFrame(std::string(65537, 'x'));
    CHECK(parser.feed(frame.substr(0, 14)).empty());
    CHECK(parser.getErrorCode() == closecode::kMessageTooBig);
}

void testParseFragmentedAndBinaryAreUnsupported() {
    FrameParser firstFragment;
    CHECK(firstFragment.feed(makeClientFrame(0x01, "a")).empty());
    CHECK(firstFragment.getErrorCode() == closecode::kUnsupportedData);
    FrameParser continuation;
    CHECK(continuation.feed(makeClientFrame(0x80, "a")).empty());
    CHECK(continuation.getErrorCode() == closecode::kUnsupportedData);
    FrameParser binary;
    CHECK(binary.feed(makeClientFrame(0x82, "a")).empty());
    CHECK(binary.getErrorCode() == closecode::kUnsupportedData);
}

void testParseBadControlFrames() {
    FrameParser tooLong;
    CHECK(tooLong.feed(makeClientFrame(0x89, std::string(126, 'x'))).empty());
    CHECK(tooLong.getErrorCode() == closecode::kProtocolError);
    FrameParser fragmented;
    CHECK(fragmented.feed(makeClientFrame(0x09, "x")).empty());
    CHECK(fragmented.getErrorCode() == closecode::kProtocolError);
    FrameParser reservedBit;
    CHECK(reservedBit.feed(makeClientFrame(0xC1, "x")).empty());
    CHECK(reservedBit.getErrorCode() == closecode::kProtocolError);
    FrameParser unknownOpcode;
    CHECK(unknownOpcode.feed(makeClientFrame(0x83, "x")).empty());
    CHECK(unknownOpcode.getErrorCode() == closecode::kProtocolError);
}

void testParseInvalidUtf8TextIsInvalidPayload() {
    for (const char* badText : {"\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xC3", "\xFF"}) {
        FrameParser parser;
        CHECK(parser.feed(makeTextFrame(badText)).empty());
        CHECK(parser.getErrorCode() == closecode::kInvalidPayload);
    }
    FrameParser validParser;
    CHECK(validParser.feed(makeTextFrame("z\xC5\xBC\xF0\x9F\x98\x80")).size() == 1);
    CHECK(validParser.getErrorCode() == 0);
}

void testParseCloseFramePayloadRules() {
    auto parseClose = [](const std::string& payload) {
        FrameParser parser;
        std::vector<Message> messages = parser.feed(makeClientFrame(0x88, payload));
        return std::make_pair(messages.size(), parser.getErrorCode());
    };
    CHECK(parseClose("") == std::make_pair(std::size_t(1), std::uint16_t(0)));
    CHECK(parseClose(std::string("\x03\xE8", 2)) == std::make_pair(std::size_t(1), std::uint16_t(0)));
    CHECK(parseClose(std::string("\x03\xE8" "bye", 5)) == std::make_pair(std::size_t(1), std::uint16_t(0)));
    CHECK(parseClose(std::string("\x0B\xB8", 2)) == std::make_pair(std::size_t(1), std::uint16_t(0)));
    CHECK(parseClose(std::string("\x03", 1)) == std::make_pair(std::size_t(0), closecode::kProtocolError));
    for (std::uint16_t badCode : {0, 999, 1004, 1005, 1006, 1012, 2999, 5000}) {
        std::string payload{static_cast<char>(badCode >> 8), static_cast<char>(badCode & 0xFF)};
        CHECK(parseClose(payload) == std::make_pair(std::size_t(0), closecode::kProtocolError));
    }
    CHECK(parseClose(std::string("\x03\xE8\xC0\xAF", 4)) == std::make_pair(std::size_t(0), closecode::kProtocolError));
}

void testMakePrintable() {
    CHECK(makePrintable("https://example.org", 200) == "https://example.org");
    CHECK(makePrintable(std::string("a\r\nb\x01\x7f\xc3z", 8), 200) == "a??b???z");
    CHECK(makePrintable(std::string(300, 'a'), 200) == std::string(200, 'a'));
    CHECK(makePrintable("", 200).empty());
}

void testBuildFrames() {
    CHECK(buildFrame(opcode::kText, "hi") == std::string("\x81\x02hi"));
    std::string medium = buildFrame(opcode::kText, std::string(126, 'a'));
    CHECK(medium.size() == 4 + 126 && static_cast<unsigned char>(medium[1]) == 126 && medium[3] == 126);
    std::string large = buildFrame(opcode::kText, std::string(65536, 'a'));
    CHECK(large.size() == 10 + 65536 && static_cast<unsigned char>(large[1]) == 127 && large[7] == 1);
    CHECK(buildCloseFrame(1003) == std::string("\x88\x02\x03\xEB", 4));
}

} // namespace

int main() {
    testSha1Vectors();
    testBase64Vectors();
    testAcceptKeyVector();
    testUpgradeGood();
    testUpgradeHeadersAreCaseInsensitive();
    testUpgradeIncomplete();
    testUpgradeBadRequests();
    testUpgradeKeyMustBeSixteenBytesOfBase64();
    testUpgradeDuplicateKeyOrVersionIsBadRequest();
    testUpgradeUnsupportedVersionReply();
    testUpgradeReportsOrigin();
    testUpgradeTargetMayHaveQuery();
    testUpgradeWrongPathIsNotFound();
    testParseMaskedText();
    testParseLengths();
    testParseByteByByteAndBatched();
    testParseUnmaskedIsProtocolError();
    testParseOversizedIsTooBig();
    testParseFragmentedAndBinaryAreUnsupported();
    testParseBadControlFrames();
    testParseInvalidUtf8TextIsInvalidPayload();
    testParseCloseFramePayloadRules();
    testBuildFrames();
    testMakePrintable();
    std::cout << "websocket_test ok\n";
    return 0;
}
