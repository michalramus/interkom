#pragma once

#include "config/ServerConfigFile.hpp"
#include "mix/Routing.hpp"
#include "state/StateDb.hpp"

#include <string>
#include <vector>

// Routing of the listed clients from the config groups, the state and the active SEND-TOs.
Routing buildRouting(const ServerSettings& settings, const StateDb& stateDb, const std::vector<std::string>& clientIds,
                     std::vector<RoutingSendTo> sendTos = {});
