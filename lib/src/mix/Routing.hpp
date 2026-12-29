#pragma once

#include "state/StateDb.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

// One client as routing sees it: its groups and its state in each.
struct RoutingClient {
    std::string clientId;
    std::vector<std::string> groupIds;
    std::map<std::string, GroupState> groupStates; // missing group = defaults
};

// An active SEND-TO: exactly one of targetClientId and targetGroupId is set.
struct RoutingSendTo {
    std::string senderId;
    std::optional<std::string> targetClientId;
    std::optional<std::string> targetGroupId;
    bool isExclusive = false;
};

// One source a listener hears, with its Mixer weight.
struct MixSource {
    std::string clientId;
    std::uint8_t weight = 0;

    bool operator==(const MixSource& other) const = default;
};

// Mixer weight for a volume percent, in 1/128 units; saturates at 255.
std::uint8_t getWeightFromVolume(int volumePercent);

// Who hears whom, computed once from clients and active SEND-TOs.
class Routing {
  public:
    Routing(std::vector<RoutingClient> clients, std::vector<RoutingSendTo> sendTos);
    // Mixes computed elsewhere, by listener id; sources with weight 0 are dropped.
    explicit Routing(const std::map<std::string, std::vector<MixSource>>& mixesByListener);

    // Sources the listener hears, sorted by client id.
    std::vector<MixSource> getMix(const std::string& listenerId) const;

    // True when the listener hears nobody, so the server sends it no RTP.
    bool isSilent(const std::string& listenerId) const;

    // True when at least one listener hears the client.
    bool needsRtpFrom(const std::string& clientId) const;

    bool operator==(const Routing& other) const = default;

  private:
    std::map<std::string, std::vector<MixSource>> mixesByListener_;
};
