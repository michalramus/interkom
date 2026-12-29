#pragma once

#include "client/ClientEffectiveConfig.hpp"
#include "client/ClientSession.hpp"

#include <vector>

// True when the client sends no voice: muted in every group (or in none) and not talking via SEND-TO.
// A pending or accepted SEND-TO counts as talking; a refused one does not.
inline bool isMediaMuted(const std::vector<ClientGroupState>& groups, const SendToStatus& sendToState) {
    const bool isSendToActive = sendToState.target.has_value() && !sendToState.errorCode.has_value();
    if (isSendToActive) return false;
    for (const ClientGroupState& group : groups) {
        if (!group.isMuted) return false;
    }
    return true;
}
