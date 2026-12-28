// Client spec parsing and the routing built from config and state.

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

void testParsesSpec() {
    const ClientSpecResult parsed = parseClientSpec("a=127.0.0.1:6001:1001");
    CHECK(parsed.spec.has_value());
    CHECK(parsed.spec->clientId == "a");
    CHECK(parsed.spec->address == "127.0.0.1");
    CHECK(parsed.spec->port == 6001);
    CHECK(parsed.spec->ssrc == 1001);
    const ClientSpecResult ipv6 = parseClientSpec("a=::1:6001:4294967295");
    CHECK(ipv6.spec.has_value() && ipv6.spec->address == "::1" && ipv6.spec->ssrc == 4294967295u);
}

void testRejectsBadSpecs() {
    for (const char* text : {"", "a", "a=127.0.0.1", "a=127.0.0.1:6001", "=127.0.0.1:6001:1", "a=:6001:1",
                             "a=127.0.0.1:0:1", "a=127.0.0.1:70000:1", "a=127.0.0.1:x:1", "a=127.0.0.1:6001:x",
                             "a=127.0.0.1:6001:4294967296", "a=127.0.0.1:6001:-1", "a=127.0.0.1:6001:", "a=127.0.0.1:6001:0"}) {
        const ClientSpecResult parsed = parseClientSpec(text);
        CHECK(!parsed.spec.has_value());
        CHECK(parsed.error.has_value());
    }
}

void testValidateSpecs() {
    const ServerSettings settings = loadSettings();
    const auto spec = [](const char* text) { return *parseClientSpec(text).spec; };
    CHECK(!validateClientSpecs(settings, {spec("a=127.0.0.1:6001:1"), spec("b=127.0.0.1:6002:2")}).has_value());
    const auto unknown = validateClientSpecs(settings, {spec("zz=127.0.0.1:6001:1")});
    CHECK(unknown.has_value() && unknown->find("zz") != std::string::npos);
    CHECK(validateClientSpecs(settings, {spec("a=127.0.0.1:6001:1"), spec("a=127.0.0.1:6002:2")}).has_value());
    CHECK(validateClientSpecs(settings, {spec("a=127.0.0.1:6001:1"), spec("b=127.0.0.1:6002:1")}).has_value());
    CHECK(validateClientSpecs(settings, {}).has_value());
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
    testParsesSpec();
    testRejectsBadSpecs();
    testValidateSpecs();
    testGroupsBecomeMixes();
    testStateMapsToMuteDeafVolume();
    testVolumeScalesWeight();
    testOnlyListedClientsAreRouted();
    std::cout << "routing_input_test ok\n";
    return 0;
}
