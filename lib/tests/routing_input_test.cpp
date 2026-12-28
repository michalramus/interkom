// The routing built from config and state.

#include "check.hpp"
#include "mix/RoutingInput.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

const char* kServerText = R"(
client "a" { name = "A" }
client "b" { name = "B" }
client "c" { name = "C" }
group "stage" { name = "Stage"
  members = ["a", "b"] }
group "foh" { name = "FOH"
  members = ["b", "c"] }
)";

ServerSettings loadSettings() {
    ServerLoadResult loaded = ServerConfigFile::parse(kServerText, "server.hcl");
    CHECK(loaded.isOk());
    return *loaded.settings;
}

StateDb loadState(const std::string& text) {
    StateLoadResult loaded = StateDb::parse(text, "state.hcl");
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

void testGroupsBecomeMixes() {
    const Routing routing = buildRouting(loadSettings(), loadState(""), {"a", "b", "c"});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", 128}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", 128}, {"c", 128}}));
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"b", 128}}));
}

void testStateMapsToMuteDeafVolume() {
    const StateDb state = loadState(R"(
client "b" {
  group "stage" {
    mute = true
  }
  group "foh" {
    volume = 50
  }
}
client "c" {
  group "foh" {
    deaf = true
  }
}
)");
    const Routing routing = buildRouting(loadSettings(), state, {"a", "b", "c"});
    CHECK(routing.getMix("a").empty());
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", 128}, {"c", 64}}));
    CHECK(routing.getMix("c").empty());
}

void testVolumeScalesWeight() {
    const StateDb state = loadState(R"(
client "c" {
  group "foh" {
    volume = 50
  }
}
)");
    const Routing routing = buildRouting(loadSettings(), state, {"a", "b", "c"});
    CHECK((routing.getMix("c") == std::vector<MixSource>{{"b", 64}}));
}

void testOnlyListedClientsAreRouted() {
    const Routing routing = buildRouting(loadSettings(), loadState(""), {"a", "b"});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", 128}}));
    CHECK((routing.getMix("b") == std::vector<MixSource>{{"a", 128}}));
}

} // namespace

int main() {
    testGroupsBecomeMixes();
    testStateMapsToMuteDeafVolume();
    testVolumeScalesWeight();
    testOnlyListedClientsAreRouted();
    std::cout << "routing_input_test ok\n";
    return 0;
}
