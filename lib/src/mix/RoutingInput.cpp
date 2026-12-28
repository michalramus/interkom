#include "mix/RoutingInput.hpp"

#include <algorithm>
#include <utility>

Routing buildRouting(const ServerSettings& settings, const StateDb& stateDb, const std::vector<std::string>& clientIds,
                     std::vector<RoutingSendTo> sendTos) {
    std::vector<RoutingClient> routingClients;
    for (const std::string& clientId : clientIds) {
        RoutingClient routingClient;
        routingClient.clientId = clientId;
        for (const GroupEntry& group : settings.groups) {
            if (std::find(group.members.begin(), group.members.end(), clientId) != group.members.end()) {
                routingClient.groupIds.push_back(group.id);
                routingClient.groupStates[group.id] = stateDb.getGroupState(clientId, group.id);
            }
        }
        routingClients.push_back(std::move(routingClient));
    }
    return Routing(std::move(routingClients), std::move(sendTos));
}
