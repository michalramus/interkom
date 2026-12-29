#pragma once

#include "control/ControlTypes.hpp"
#include "control/WebSocket.hpp"
#include "protocol/Frame.hpp"

#include <asio.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace control {

// Called with the response, or with nothing on timeout or connection close.
using ResponseCallback = std::function<void(std::optional<protocol::Frame> response)>;

// What the server lets the protocol layer do with connections.
class ControlLink {
public:
    virtual ~ControlLink() = default;
    // Sends a request with the next server frame id of this connection.
    virtual void sendRequest(ConnectionId connectionId, protocol::Frame request, ResponseCallback onResponse) = 0;
    // Closes the connection once its queued writes are sent.
    virtual void closeConnection(ConnectionId connectionId) = 0;
    // The remote IP of the connection, empty if it is gone.
    virtual std::string getPeerAddress(ConnectionId connectionId) const = 0;
};

// Receives decoded requests and connection events, all on the control thread.
class ControlHandler {
public:
    virtual ~ControlHandler() = default;
    // The response to send, or nothing to send none.
    virtual std::optional<protocol::Frame> onRequest(ConnectionId connectionId, const protocol::Frame& request) = 0;
    virtual void onDisconnected(ConnectionId connectionId) = 0;
    // True while the connection is bound to a session; a raw connection without one is closed after a deadline.
    virtual bool hasSession(ConnectionId) const { return true; }
    // Called every tickInterval, e.g. for session expiry.
    virtual void onTick() {}
};

// Receives WebSocket text messages when the server runs WebSocket only (v2).
class WebSocketMessageSink {
public:
    virtual ~WebSocketMessageSink() = default;
    // One text message, not decoded.
    virtual void onWebSocketMessage(ConnectionId connectionId, std::string text) = 0;
    virtual void onWebSocketClosed(ConnectionId connectionId) = 0;
};

struct ControlServerConfig {
    std::string bindAddress = "0.0.0.0";
    std::uint16_t controlPort = 7000; // 0 picks a free port
    std::chrono::milliseconds requestTimeout{5000};
    std::chrono::milliseconds tickInterval{1000};
    std::chrono::milliseconds acceptRetryDelay{100}; // pause after a failed accept
    std::size_t maxQueuedWriteBytes = 1024 * 1024;   // a connection over this is dropped
    std::size_t maxConnections = 512;                // more are accepted and closed at once
    std::chrono::milliseconds sniffDeadline{5000};   // first bytes must arrive within this
    std::chrono::milliseconds registerDeadline{30000}; // a raw connection needs a session within this
};

// TCP server of the RAPTOR protocol; everything runs on the io_context's thread.
class ControlServer : public ControlLink {
public:
    ControlServer(asio::io_context& ioContext, ControlServerConfig config);
    ~ControlServer() override;

    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    // Binds, listens and starts accepting; throws asio::system_error if binding fails.
    void start(ControlHandler& handler);
    // Listens for WebSocket only: other first bytes close the connection, text messages go to the sink.
    void startWebSocketOnly(WebSocketMessageSink& sink, std::size_t maxMessageBytes);
    // Stops accepting and closes every connection.
    void stop();
    std::uint16_t getLocalPort() const;
    std::size_t getConnectionCount() const { return connections_.size(); }

    void sendRequest(ConnectionId connectionId, protocol::Frame request, ResponseCallback onResponse) override;
    void closeConnection(ConnectionId connectionId) override;
    std::string getPeerAddress(ConnectionId connectionId) const override;
    // Sends one text message on a WebSocket connection.
    void sendWebSocketText(ConnectionId connectionId, std::string_view text);

private:
    struct Connection;

    void listen();
    void acceptNext();
    void scheduleTick();
    void dropIdleConnections();
    void readNext(const std::shared_ptr<Connection>& connection);
    void handleBytes(const std::shared_ptr<Connection>& connection, std::string_view bytes);
    void sniffPrefix(const std::shared_ptr<Connection>& connection, std::string_view bytes);
    void feedHttp(const std::shared_ptr<Connection>& connection, std::string_view bytes);
    void feedWebSocket(const std::shared_ptr<Connection>& connection, std::string_view bytes);
    void feedRaw(const std::shared_ptr<Connection>& connection, std::string_view bytes);
    void handleLine(const std::shared_ptr<Connection>& connection, const protocol::LineSplitter::Line& line);
    void handleResponse(const std::shared_ptr<Connection>& connection, protocol::Frame response);
    void queueFrame(const std::shared_ptr<Connection>& connection, std::string encodedFrame);
    void queueWrite(const std::shared_ptr<Connection>& connection, std::string bytes);
    void writeNext(const std::shared_ptr<Connection>& connection);
    void closeAfterWrites(const std::shared_ptr<Connection>& connection);
    void dropConnection(std::shared_ptr<Connection> connection);

    asio::io_context& ioContext_;
    ControlServerConfig config_;
    asio::ip::tcp::acceptor acceptor_;
    asio::steady_timer tickTimer_;
    asio::steady_timer acceptRetryTimer_;
    bool isAcceptFailing_ = false;
    ControlHandler* handler_ = nullptr;
    WebSocketMessageSink* messageSink_ = nullptr;
    std::size_t maxMessageBytes_ = websocket::kMaxMessageBytes;
    bool isStopped_ = false;
    ConnectionId nextConnectionId_ = 1;
    std::map<ConnectionId, std::shared_ptr<Connection>> connections_;
};

} // namespace control
