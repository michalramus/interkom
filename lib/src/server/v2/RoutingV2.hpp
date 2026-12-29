#pragma once

#include "mix/Routing.hpp"
#include "state/KeyStateDb.hpp"

#include <map>
#include <string>
#include <vector>

namespace v2 {

// One client with a session as the v2 mix rules see it.
struct RoutingClientV2 {
    std::string clientId;
    std::string name;
    bool isOnline = false;
    std::vector<ClientKey> keys; // display order
};

// One client a listener hears, as TALKERS lists it.
struct TalkerRecord {
    std::string name;
    bool isDirect = false;
    std::string group; // the first group in the listener's key order, without a direct talk

    bool operator==(const TalkerRecord& other) const = default;
};

// Who hears whom by the v2 mix rules (docs/protocol/README.md, Mix rules), computed once.
class RoutingV2 {
public:
    RoutingV2(const std::vector<RoutingClientV2>& clients, double dimDb);

    // Sources the listener hears with their weights, sorted by client id.
    std::vector<MixSource> getMix(const std::string& listenerName) const;
    // Direct talkers first, then by name; a direct talker only while it is online.
    std::vector<TalkerRecord> getTalkers(const std::string& listenerName) const;
    // Whether an online direct talker dims the listener's other sources.
    bool isDimmed(const std::string& listenerName) const;
    // The mixes keyed by listener client id, for the audio graph.
    Routing getRouting() const;

private:
    struct ListenerResult {
        std::string clientId;
        std::vector<MixSource> mix;
        std::vector<TalkerRecord> talkers;
        bool isDimmed = false;
    };

    std::map<std::string, ListenerResult> resultsByName_;
};

} // namespace v2
