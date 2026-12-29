#pragma once

#include "control/PeerRef.hpp"
#include "protocol/Frame.hpp"

#include <cstdint>
#include <functional>
#include <optional>

namespace control {

// Called with the response, or with nothing when the request failed, was replaced or its session is gone.
using DeliveryCallback = std::function<void(std::optional<protocol::Frame> response)>;
// Names one pending server request across its resends.
using RequestHandle = std::uint64_t;

// Sends server requests to sessions; UdpControlServer is the real one.
class RequestSender {
public:
    virtual ~RequestSender() = default;
    virtual RequestHandle sendRequest(const SessionKey& session, protocol::Frame request, protocol::Delivery delivery,
                                      DeliveryCallback onResponse) = 0;
    // Stops resending a request; its callback is not called.
    virtual void cancelRequest(RequestHandle requestHandle) = 0;
    // Ends every pending request to the session with an empty callback.
    virtual void dropSessionRequests(const SessionKey& session) = 0;
    // A new instance drops the old instances' cached responses.
    virtual void acceptSessionInstance(const SessionKey& session) = 0;
};

} // namespace control
