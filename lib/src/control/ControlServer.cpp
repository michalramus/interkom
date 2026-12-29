#include "control/ControlServer.hpp"

#include "control/WebSocket.hpp"

#include <array>
#include <deque>
#include <iostream>
#include <utility>
#include <vector>

namespace control {

namespace {

constexpr std::string_view kRawPrefix = "RAPTOR:";
constexpr std::string_view kHttpPrefix = "GET ";
constexpr std::string_view kWebSocketPath = "/raptor";

// True if text is the start of prefix or prefix itself.
bool isPrefixStart(std::string_view text, std::string_view prefix) {
    return text.size() <= prefix.size() && prefix.compare(0, text.size(), text) == 0;
}

} // namespace

struct ControlServer::Connection {
    enum class Mode { Sniffing, Raw, Http, WebSocket };

    struct PendingRequest {
        ResponseCallback onResponse;
        std::unique_ptr<asio::steady_timer> timeoutTimer;
    };

    Connection(ConnectionId id, asio::ip::tcp::socket openSocket, std::size_t maxMessageBytes)
        : connectionId(id), socket(std::move(openSocket)), frameParser(maxMessageBytes) {}

    ConnectionId connectionId;
    asio::ip::tcp::socket socket;
    std::chrono::steady_clock::time_point acceptedTime = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastSessionTime = acceptedTime;
    std::string peerAddress;
    Mode mode = Mode::Sniffing;
    std::string sniffedBytes;
    protocol::LineSplitter lineSplitter;
    websocket::FrameParser frameParser;
    std::array<char, 4096> readBuffer{};
    std::deque<std::string> writeQueue;
    std::size_t queuedWriteBytes = 0;
    bool isWriting = false;
    bool isClosing = false; // close once the write queue is empty
    bool isDropped = false;
    std::uint32_t nextFrameId = 1;
    std::map<std::uint32_t, PendingRequest> pendingRequests;
};

ControlServer::ControlServer(asio::io_context& ioContext, ControlServerConfig config)
    : ioContext_(ioContext), config_(std::move(config)), acceptor_(ioContext), tickTimer_(ioContext), acceptRetryTimer_(ioContext) {}

ControlServer::~ControlServer() {
    handler_ = nullptr;
    messageSink_ = nullptr;
    stop();
}

void ControlServer::start(ControlHandler& handler) {
    handler_ = &handler;
    listen();
}

void ControlServer::startWebSocketOnly(WebSocketMessageSink& sink, std::size_t maxMessageBytes) {
    messageSink_ = &sink;
    maxMessageBytes_ = maxMessageBytes;
    listen();
}

void ControlServer::listen() {
    isStopped_ = false;
    asio::ip::tcp::endpoint endpoint(asio::ip::make_address(config_.bindAddress), config_.controlPort);
    acceptor_.open(endpoint.protocol());
#ifndef _WIN32
    acceptor_.set_option(asio::ip::tcp::acceptor::reuse_address(true));
#endif
    if (endpoint.protocol() == asio::ip::tcp::v6()) {
        acceptor_.set_option(asio::ip::v6_only(false));
    }
    acceptor_.bind(endpoint);
    acceptor_.listen();
    acceptNext();
    scheduleTick();
}

void ControlServer::stop() {
    isStopped_ = true;
    asio::error_code ignoredError;
    acceptor_.close(ignoredError);
    tickTimer_.cancel();
    acceptRetryTimer_.cancel();
    while (!connections_.empty()) dropConnection(connections_.begin()->second);
}

std::uint16_t ControlServer::getLocalPort() const {
    return acceptor_.local_endpoint().port();
}

void ControlServer::acceptNext() {
    acceptor_.async_accept([this](asio::error_code acceptError, asio::ip::tcp::socket socket) {
        if (isStopped_ || acceptError == asio::error::operation_aborted || !acceptor_.is_open()) return;
        if (acceptError) {
            if (!isAcceptFailing_) std::cerr << "control accept failed: " << acceptError.message() << "\n";
            isAcceptFailing_ = true;
            acceptRetryTimer_.expires_after(config_.acceptRetryDelay);
            acceptRetryTimer_.async_wait([this](asio::error_code waitError) {
                if (isStopped_ || waitError) return;
                acceptNext();
            });
            return;
        }
        isAcceptFailing_ = false;
        if (connections_.size() >= config_.maxConnections) {
            asio::error_code ignoredError;
            socket.close(ignoredError);
            acceptNext();
            return;
        }
        auto connection = std::make_shared<Connection>(nextConnectionId_++, std::move(socket), maxMessageBytes_);
        asio::error_code addressError;
        asio::ip::tcp::endpoint remoteEndpoint = connection->socket.remote_endpoint(addressError);
        if (!addressError) connection->peerAddress = remoteEndpoint.address().to_string();
        connections_[connection->connectionId] = connection;
        readNext(connection);
        acceptNext();
    });
}

void ControlServer::scheduleTick() {
    if (isStopped_) return;
    tickTimer_.expires_after(config_.tickInterval);
    tickTimer_.async_wait([this](asio::error_code waitError) {
        if (isStopped_ || waitError) return;
        dropIdleConnections();
        if (handler_ != nullptr) handler_->onTick();
        scheduleTick();
    });
}

void ControlServer::dropIdleConnections() {
    auto now = std::chrono::steady_clock::now();
    std::vector<std::shared_ptr<Connection>> idleConnections;
    for (auto& [connectionId, connection] : connections_) {
        if (connection->mode == Connection::Mode::Sniffing || connection->mode == Connection::Mode::Http) {
            if (now - connection->acceptedTime > config_.sniffDeadline) idleConnections.push_back(connection);
        } else {
            if (handler_ == nullptr || handler_->hasSession(connectionId)) connection->lastSessionTime = now;
            else if (now - connection->lastSessionTime > config_.registerDeadline) idleConnections.push_back(connection);
        }
    }
    for (auto& connection : idleConnections) dropConnection(connection);
}

void ControlServer::readNext(const std::shared_ptr<Connection>& connection) {
    connection->socket.async_read_some(asio::buffer(connection->readBuffer),
                                       [this, connection](asio::error_code readError, std::size_t byteCount) {
                                           if (connection->isDropped) return;
                                           if (readError) {
                                               dropConnection(connection);
                                               return;
                                           }
                                           handleBytes(connection, std::string_view(connection->readBuffer.data(), byteCount));
                                           if (!connection->isDropped && !connection->isClosing) readNext(connection);
                                       });
}

void ControlServer::handleBytes(const std::shared_ptr<Connection>& connection, std::string_view bytes) {
    switch (connection->mode) {
    case Connection::Mode::Sniffing:
        sniffPrefix(connection, bytes);
        break;
    case Connection::Mode::Raw:
        feedRaw(connection, bytes);
        break;
    case Connection::Mode::Http:
        feedHttp(connection, bytes);
        break;
    case Connection::Mode::WebSocket:
        feedWebSocket(connection, bytes);
        break;
    }
}

void ControlServer::sniffPrefix(const std::shared_ptr<Connection>& connection, std::string_view bytes) {
    connection->sniffedBytes.append(bytes);
    const std::string& sniffedBytes = connection->sniffedBytes;
    bool isRawAccepted = messageSink_ == nullptr;
    if (isRawAccepted && sniffedBytes.size() >= kRawPrefix.size() && sniffedBytes.compare(0, kRawPrefix.size(), kRawPrefix) == 0) {
        connection->mode = Connection::Mode::Raw;
        std::string bufferedBytes = std::move(connection->sniffedBytes);
        feedRaw(connection, bufferedBytes);
        return;
    }
    if (sniffedBytes.size() >= kHttpPrefix.size() && sniffedBytes.compare(0, kHttpPrefix.size(), kHttpPrefix) == 0) {
        connection->mode = Connection::Mode::Http;
        std::string bufferedBytes = std::move(connection->sniffedBytes);
        feedHttp(connection, bufferedBytes);
        return;
    }
    bool isRawPossible = isRawAccepted && isPrefixStart(sniffedBytes, kRawPrefix);
    if (!isRawPossible && !isPrefixStart(sniffedBytes, kHttpPrefix)) dropConnection(connection);
}

void ControlServer::feedHttp(const std::shared_ptr<Connection>& connection, std::string_view bytes) {
    if (connection->isClosing) return;
    connection->sniffedBytes.append(bytes);
    websocket::UpgradeRequest request = websocket::parseUpgradeRequest(connection->sniffedBytes, kWebSocketPath);
    switch (request.status) {
    case websocket::UpgradeRequest::Status::Incomplete:
        return;
    case websocket::UpgradeRequest::Status::BadRequest:
        queueWrite(connection, websocket::buildHttpError(400));
        closeAfterWrites(connection);
        return;
    case websocket::UpgradeRequest::Status::UnsupportedVersion:
        queueWrite(connection, websocket::buildHttpError(426));
        closeAfterWrites(connection);
        return;
    case websocket::UpgradeRequest::Status::NotFound:
        queueWrite(connection, websocket::buildHttpError(404));
        closeAfterWrites(connection);
        return;
    case websocket::UpgradeRequest::Status::Ok:
        break;
    }
    std::cerr << "control websocket upgrade from " << connection->peerAddress << " origin: " << (request.origin.empty() ? "none" : websocket::makePrintable(request.origin, 200)) << "\n";
    connection->mode = Connection::Mode::WebSocket;
    connection->lastSessionTime = std::chrono::steady_clock::now();
    queueWrite(connection, websocket::buildUpgradeResponse(request.clientKey));
    std::string leftoverBytes = connection->sniffedBytes.substr(request.headerBytes);
    connection->sniffedBytes.clear();
    if (!leftoverBytes.empty()) feedWebSocket(connection, leftoverBytes);
}

void ControlServer::feedWebSocket(const std::shared_ptr<Connection>& connection, std::string_view bytes) {
    std::vector<websocket::Message> messages = connection->frameParser.feed(bytes);
    for (websocket::Message& message : messages) {
        if (connection->isDropped || connection->isClosing) return;
        switch (message.opcode) {
        case websocket::opcode::kText: {
            if (messageSink_ != nullptr) {
                messageSink_->onWebSocketMessage(connection->connectionId, std::move(message.payload));
                break;
            }
            std::string_view lineEnding = "\r\n";
            if (message.payload.size() >= 2 && message.payload.compare(message.payload.size() - 2, 2, lineEnding) == 0) message.payload.resize(message.payload.size() - 2);
            else if (!message.payload.empty() && message.payload.back() == '\n') message.payload.pop_back();
            if (message.payload.find_first_of("\r\n") != std::string::npos) {
                queueFrame(connection, protocol::encode(protocol::makeErrorResponse(0, protocol::code::kBadFrame, "line break inside frame")));
                break;
            }
            handleLine(connection, protocol::LineSplitter::Line{std::move(message.payload), false});
            break;
        }
        case websocket::opcode::kPing:
            queueWrite(connection, websocket::buildFrame(websocket::opcode::kPong, message.payload));
            break;
        case websocket::opcode::kClose:
            queueWrite(connection, websocket::buildFrame(websocket::opcode::kClose, message.payload.substr(0, 2)));
            closeAfterWrites(connection);
            break;
        default:
            break;
        }
    }
    if (connection->isDropped || connection->isClosing) return;
    if (connection->frameParser.getErrorCode() != 0) {
        queueWrite(connection, websocket::buildCloseFrame(connection->frameParser.getErrorCode()));
        closeAfterWrites(connection);
    }
}

void ControlServer::feedRaw(const std::shared_ptr<Connection>& connection, std::string_view bytes) {
    for (const protocol::LineSplitter::Line& line : connection->lineSplitter.feed(bytes)) {
        if (connection->isDropped || connection->isClosing) return;
        handleLine(connection, line);
    }
}

void ControlServer::handleLine(const std::shared_ptr<Connection>& connection, const protocol::LineSplitter::Line& line) {
    if (line.isTooLong) {
        queueFrame(connection, protocol::encode(protocol::makeErrorResponse(0, protocol::code::kFrameTooLong, "frame too long")));
        return;
    }
    protocol::DecodeResult decoded = protocol::decode(line.text);
    if (!decoded.isOk()) {
        if (!decoded.error->isAnswerable()) return;
        queueFrame(connection, protocol::encode(protocol::makeErrorResponse(*decoded.error)));
        if (decoded.error->code == protocol::code::kVersionNotSupported) closeAfterWrites(connection);
        return;
    }
    protocol::Frame& frame = *decoded.frame;
    if (frame.isResponse()) {
        handleResponse(connection, std::move(frame));
        return;
    }
    const protocol::CommandInfo* commandInfo = protocol::findCommand(frame.commandClass, frame.commandId);
    if (commandInfo == nullptr || !commandInfo->isAcceptedFrom(protocol::Side::Client)) {
        protocol::Frame response = protocol::makeResponse(frame, protocol::code::kUnknownCommand);
        response.args.emplace_back("error", "not accepted from a client");
        queueFrame(connection, protocol::encode(response));
        return;
    }
    std::optional<protocol::Frame> response = handler_->onRequest(connection->connectionId, frame);
    if (response && !connection->isDropped) queueFrame(connection, protocol::encode(*response));
}

void ControlServer::handleResponse(const std::shared_ptr<Connection>& connection, protocol::Frame response) {
    auto pendingIt = connection->pendingRequests.find(response.frameId);
    if (pendingIt == connection->pendingRequests.end()) return;
    ResponseCallback onResponse = std::move(pendingIt->second.onResponse);
    pendingIt->second.timeoutTimer->cancel();
    connection->pendingRequests.erase(pendingIt);
    onResponse(std::move(response));
}

void ControlServer::sendRequest(ConnectionId connectionId, protocol::Frame request, ResponseCallback onResponse) {
    auto connectionIt = connections_.find(connectionId);
    if (connectionIt == connections_.end() || connectionIt->second->isClosing) {
        asio::post(ioContext_, [onResponse = std::move(onResponse)] { onResponse(std::nullopt); });
        return;
    }
    std::shared_ptr<Connection> connection = connectionIt->second;
    std::uint32_t frameId = connection->nextFrameId;
    connection->nextFrameId = frameId == 0xFFFFFFFFu ? 1 : frameId + 1;
    request.frameId = frameId;
    request.responseCode.reset();

    Connection::PendingRequest pendingRequest;
    pendingRequest.onResponse = std::move(onResponse);
    pendingRequest.timeoutTimer = std::make_unique<asio::steady_timer>(ioContext_, config_.requestTimeout);
    pendingRequest.timeoutTimer->async_wait([connection, frameId](asio::error_code waitError) {
        if (waitError) return;
        auto pendingIt = connection->pendingRequests.find(frameId);
        if (pendingIt == connection->pendingRequests.end()) return;
        ResponseCallback timedOutCallback = std::move(pendingIt->second.onResponse);
        connection->pendingRequests.erase(pendingIt);
        timedOutCallback(std::nullopt);
    });
    connection->pendingRequests[frameId] = std::move(pendingRequest);
    queueFrame(connection, protocol::encode(request));
}

void ControlServer::closeConnection(ConnectionId connectionId) {
    auto connectionIt = connections_.find(connectionId);
    if (connectionIt == connections_.end()) return;
    std::shared_ptr<Connection> connection = connectionIt->second;
    if (connection->mode == Connection::Mode::WebSocket && !connection->isClosing) {
        queueWrite(connection, websocket::buildCloseFrame(websocket::closecode::kNormal));
    }
    closeAfterWrites(connection);
}

void ControlServer::sendWebSocketText(ConnectionId connectionId, std::string_view text) {
    auto connectionIt = connections_.find(connectionId);
    if (connectionIt == connections_.end() || connectionIt->second->mode != Connection::Mode::WebSocket) return;
    if (connectionIt->second->isClosing) return;
    queueWrite(connectionIt->second, websocket::buildFrame(websocket::opcode::kText, text));
}

std::string ControlServer::getPeerAddress(ConnectionId connectionId) const {
    auto connectionIt = connections_.find(connectionId);
    return connectionIt == connections_.end() ? std::string() : connectionIt->second->peerAddress;
}

void ControlServer::queueFrame(const std::shared_ptr<Connection>& connection, std::string encodedFrame) {
    if (connection->mode != Connection::Mode::WebSocket) {
        queueWrite(connection, std::move(encodedFrame));
        return;
    }
    if (!encodedFrame.empty() && encodedFrame.back() == '\n') encodedFrame.pop_back();
    queueWrite(connection, websocket::buildFrame(websocket::opcode::kText, encodedFrame));
}

void ControlServer::queueWrite(const std::shared_ptr<Connection>& connection, std::string bytes) {
    if (connection->isDropped) return;
    if (connection->queuedWriteBytes + bytes.size() > config_.maxQueuedWriteBytes) {
        dropConnection(connection);
        return;
    }
    connection->queuedWriteBytes += bytes.size();
    connection->writeQueue.push_back(std::move(bytes));
    if (!connection->isWriting) writeNext(connection);
}

void ControlServer::writeNext(const std::shared_ptr<Connection>& connection) {
    if (connection->writeQueue.empty()) {
        if (connection->isClosing) dropConnection(connection);
        return;
    }
    connection->isWriting = true;
    asio::async_write(connection->socket, asio::buffer(connection->writeQueue.front()),
                      [this, connection](asio::error_code writeError, std::size_t) {
                          connection->isWriting = false;
                          if (connection->isDropped) return;
                          if (writeError) {
                              dropConnection(connection);
                              return;
                          }
                          connection->queuedWriteBytes -= connection->writeQueue.front().size();
                          connection->writeQueue.pop_front();
                          writeNext(connection);
                      });
}

void ControlServer::closeAfterWrites(const std::shared_ptr<Connection>& connection) {
    if (connection->isDropped || connection->isClosing) return;
    connection->isClosing = true;
    if (!connection->isWriting) writeNext(connection);
}

// Takes the connection by value: the map entry it may alias is erased here.
void ControlServer::dropConnection(std::shared_ptr<Connection> connection) {
    if (connection->isDropped) return;
    connection->isDropped = true;
    asio::error_code ignoredError;
    connection->socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignoredError);
    connection->socket.close(ignoredError);
    connections_.erase(connection->connectionId);

    std::map<std::uint32_t, Connection::PendingRequest> pendingRequests = std::move(connection->pendingRequests);
    connection->pendingRequests.clear();
    for (auto& [frameId, pendingRequest] : pendingRequests) {
        pendingRequest.timeoutTimer->cancel();
        pendingRequest.onResponse(std::nullopt);
    }
    if (handler_ != nullptr) handler_->onDisconnected(connection->connectionId);
    if (messageSink_ != nullptr && connection->mode == Connection::Mode::WebSocket) messageSink_->onWebSocketClosed(connection->connectionId);
}

} // namespace control
