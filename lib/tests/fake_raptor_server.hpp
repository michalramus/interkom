#pragma once

#include "check.hpp"
#include "protocol/Frame.hpp"

#include <asio.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Runs the io_context until the predicate holds; false on timeout.
inline bool runUntil(asio::io_context& ioContext, const std::function<bool()>& predicate,
                     std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        ioContext.run_one_for(std::chrono::milliseconds(5));
    }
    return true;
}

// Runs the io_context for a fixed time.
inline void runFor(asio::io_context& ioContext, std::chrono::milliseconds duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) ioContext.run_one_for(std::chrono::milliseconds(5));
}

inline protocol::Frame makeRequest(std::string command, std::uint32_t commandClass, std::uint32_t commandId,
                                   std::vector<std::pair<std::string, std::string>> args = {}) {
    protocol::Frame request;
    request.command = std::move(command);
    request.commandClass = commandClass;
    request.commandId = commandId;
    request.args = std::move(args);
    return request;
}

// A scripted RAPTOR server on loopback; by default it answers like a server with groups stage and foh.
struct FakeRaptorServer {
    struct Connection {
        explicit Connection(asio::io_context& ioContext) : socket(ioContext) {}
        asio::ip::tcp::socket socket;
        std::array<char, 4096> readBuffer{};
        protocol::LineSplitter lineSplitter;
        bool isOpen = true;
    };

    asio::io_context& ioContext;
    asio::ip::tcp::acceptor acceptor;
    std::uint16_t port = 0;
    std::vector<std::shared_ptr<Connection>> connections;
    std::vector<protocol::Frame> receivedRequests;
    std::vector<protocol::Frame> receivedResponses;
    // Returns the response to send, or nothing to stay silent; empty uses answerDefault.
    std::function<std::optional<protocol::Frame>(const protocol::Frame&)> answer;
    std::vector<std::string> groupIds{"stage", "foh"};
    std::map<std::string, bool> muteByGroup{{"stage", false}, {"foh", true}};
    std::map<std::string, bool> deafByGroup{{"stage", false}, {"foh", false}};
    std::string peerClientId = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
    std::uint32_t pingIntervalMs = 30;
    std::uint32_t nextServerFrameId = 1;

    explicit FakeRaptorServer(asio::io_context& io) : ioContext(io), acceptor(io) { listen(0); }

    void listen(std::uint16_t listenPort) {
        const asio::ip::tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), listenPort);
        acceptor.open(endpoint.protocol());
        acceptor.set_option(asio::socket_base::reuse_address(true));
        acceptor.bind(endpoint);
        acceptor.listen();
        port = acceptor.local_endpoint().port();
        acceptNext();
    }

    // Closes everything, as if the server process died.
    void stop() {
        asio::error_code ignoredError;
        acceptor.close(ignoredError);
        for (auto& connection : connections) closeConnection(*connection);
    }

    void restart() { listen(port); }

    void closeConnection(Connection& connection) {
        asio::error_code ignoredError;
        connection.socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignoredError);
        connection.socket.close(ignoredError);
        connection.isOpen = false;
    }

    std::size_t getOpenConnectionCount() const {
        std::size_t openCount = 0;
        for (const auto& connection : connections) openCount += connection->isOpen ? 1 : 0;
        return openCount;
    }

    void acceptNext() {
        auto connection = std::make_shared<Connection>(ioContext);
        acceptor.async_accept(connection->socket, [this, connection](const asio::error_code& error) {
            if (error) return;
            connections.push_back(connection);
            readNext(connection);
            acceptNext();
        });
    }

    void readNext(const std::shared_ptr<Connection>& connection) {
        connection->socket.async_read_some(
            asio::buffer(connection->readBuffer),
            [this, connection](const asio::error_code& error, std::size_t byteCount) {
                if (error) {
                    connection->isOpen = false;
                    return;
                }
                const std::string_view receivedBytes(connection->readBuffer.data(), byteCount);
                for (const auto& line : connection->lineSplitter.feed(receivedBytes)) {
                    if (connection->isOpen) handleLine(*connection, line.text);
                }
                if (connection->isOpen) readNext(connection);
            });
    }

    void handleLine(Connection& connection, const std::string& line) {
        protocol::DecodeResult decoded = protocol::decode(line);
        CHECK(decoded.isOk());
        if (decoded.frame->isResponse()) {
            receivedResponses.push_back(*decoded.frame);
            return;
        }
        receivedRequests.push_back(*decoded.frame);
        const auto response = answer ? answer(*decoded.frame) : answerDefault(*decoded.frame);
        if (response) writeFrame(connection, *response);
    }

    void writeFrame(Connection& connection, const protocol::Frame& frame) {
        asio::error_code ignoredError;
        asio::write(connection.socket, asio::buffer(protocol::encode(frame)), ignoredError);
    }

    // Sends a server request on the newest connection and returns its frame id.
    std::uint32_t sendRequest(protocol::Frame request) {
        request.frameId = nextServerFrameId++;
        writeFrame(*connections.back(), request);
        return request.frameId;
    }

    std::string getGroupsText() const {
        std::string groupsText;
        for (const std::string& groupId : groupIds) groupsText += (groupsText.empty() ? "" : ",") + groupId;
        return groupsText;
    }

    std::vector<std::pair<std::string, std::string>> getConfigArgs() const {
        std::vector<std::pair<std::string, std::string>> configArgs{
            {"known", "1"},           {"name", "Anna"},
            {"audio.sampleRate", "12000"}, {"audio.framesPerChunk", "32"},
            {"ping.intervalMs", std::to_string(pingIntervalMs)}, {"groups", getGroupsText()}};
        for (const std::string& groupId : groupIds) {
            configArgs.emplace_back("groups." + groupId + ".name", groupId);
            configArgs.emplace_back("groups." + groupId + ".mute", muteByGroup.at(groupId) ? "1" : "0");
            configArgs.emplace_back("groups." + groupId + ".deaf", deafByGroup.at(groupId) ? "1" : "0");
            configArgs.emplace_back("groups." + groupId + ".volume", "100");
        }
        configArgs.emplace_back("clients", peerClientId);
        configArgs.emplace_back("clients." + peerClientId + ".name", "Ben");
        return configArgs;
    }

    // Adds the state of one kind for every group, as in mute/deaf responses.
    void appendStateArgs(protocol::Frame& response, const std::map<std::string, bool>& flagByGroup,
                         const std::string& flagName) const {
        response.args.emplace_back("groups", getGroupsText());
        for (const std::string& groupId : groupIds) {
            response.args.emplace_back("groups." + groupId + "." + flagName, flagByGroup.at(groupId) ? "1" : "0");
        }
    }

    // Applies a client mute/deaf command and answers with the resulting state.
    protocol::Frame answerStateCommand(const protocol::Frame& request) {
        const bool isMuteKind = request.command == "MUTE" || request.command == "UNMUTE";
        const bool flagValue = request.command == "MUTE" || request.command == "DEAF";
        std::map<std::string, bool>& flagByGroup = isMuteKind ? muteByGroup : deafByGroup;
        protocol::Frame response = protocol::makeResponse(request, protocol::code::kOk);
        if (const std::string* groupId = request.getArg("group")) {
            if (flagByGroup.contains(*groupId)) flagByGroup[*groupId] = flagValue;
            else response.responseCode = protocol::code::kNotFound;
        } else {
            for (auto& groupAndFlag : flagByGroup) groupAndFlag.second = flagValue;
        }
        appendStateArgs(response, flagByGroup, isMuteKind ? "mute" : "deaf");
        return response;
    }

    std::optional<protocol::Frame> answerDefault(const protocol::Frame& request) {
        if (request.command == "REGISTER") {
            protocol::Frame response = protocol::makeResponse(request, protocol::code::kOk);
            response.args = {{"serverRtpPort", "5004"}, {"versions", "1"}};
            for (auto& configArg : getConfigArgs()) response.args.push_back(std::move(configArg));
            return response;
        }
        if (request.command == "MUTE" || request.command == "UNMUTE" || request.command == "DEAF" ||
            request.command == "UNDEAF") {
            return answerStateCommand(request);
        }
        return protocol::makeResponse(request, protocol::code::kOk);
    }

    std::vector<protocol::Frame> getRequests(const std::string& command) const {
        std::vector<protocol::Frame> matchingRequests;
        for (const auto& request : receivedRequests) {
            if (request.command == command) matchingRequests.push_back(request);
        }
        return matchingRequests;
    }
};
