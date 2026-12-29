#pragma once

#include "control/ControlTypes.hpp"

#include <asio.hpp>

#include <compare>
#include <string>
#include <variant>

namespace control {

// One WebSocket connection of the control port.
struct WebSocketPeer {
    ConnectionId connectionId = 0;
    auto operator<=>(const WebSocketPeer&) const = default;
};

// Where control frames come from and go to: a UDP address or a WebSocket connection.
using PeerRef = std::variant<asio::ip::udp::endpoint, WebSocketPeer>;

// A session is keyed by client id and instance.
struct SessionKey {
    std::string clientId;
    std::string instance;
    auto operator<=>(const SessionKey&) const = default;
};

inline bool isUdpPeer(const PeerRef& peer) {
    return std::holds_alternative<asio::ip::udp::endpoint>(peer);
}

// The peer for logs, e.g. 10.0.0.5:7700 or ws#3.
inline std::string describePeer(const PeerRef& peer) {
    if (const auto* endpoint = std::get_if<asio::ip::udp::endpoint>(&peer)) {
        return endpoint->address().to_string() + ":" + std::to_string(endpoint->port());
    }
    return "ws#" + std::to_string(std::get<WebSocketPeer>(peer).connectionId);
}

} // namespace control
