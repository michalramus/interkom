// Mixes by listener: volume to weight, zero weights dropped, silent listeners.

#include "check.hpp"
#include "mix/Routing.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

const std::uint8_t kUnity = 128;

void volumeMapsToWeightWithUnityAt100() {
    CHECK(getWeightFromVolume(0) == 0);
    CHECK(getWeightFromVolume(50) == 64);
    CHECK(getWeightFromVolume(100) == 128);
    CHECK(getWeightFromVolume(150) == 192);
    CHECK(getWeightFromVolume(199) == 255);
    CHECK(getWeightFromVolume(200) == 255);
    CHECK(getWeightFromVolume(-5) == 0);
}

void zeroWeightSourcesAreDropped() {
    Routing routing({{"a", {{"b", kUnity}, {"c", 0}}}, {"b", {{"c", 0}}}});
    CHECK((routing.getMix("a") == std::vector<MixSource>{{"b", kUnity}}));
    CHECK(routing.isSilent("b"));
    CHECK(routing.isSilent("unknown"));
}

void needsRtpOnlyFromHeardSources() {
    Routing routing({{"a", {{"b", kUnity}}}, {"b", {}}});
    CHECK(routing.needsRtpFrom("b"));
    CHECK(!routing.needsRtpFrom("a"));
}

void equalMixesCompareEqual() {
    CHECK(Routing({{"a", {{"b", kUnity}}}}) == Routing({{"a", {{"b", kUnity}}}}));
    CHECK(!(Routing({{"a", {{"b", kUnity}}}}) == Routing({{"a", {{"b", 64}}}})));
}

} // namespace

int main() {
    volumeMapsToWeightWithUnityAt100();
    zeroWeightSourcesAreDropped();
    needsRtpOnlyFromHeardSources();
    equalMixesCompareEqual();
    std::cout << "routing: ok\n";
    return 0;
}
