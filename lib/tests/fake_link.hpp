#pragma once

#include "control/ControlServer.hpp"
#include "protocol/Frame.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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
