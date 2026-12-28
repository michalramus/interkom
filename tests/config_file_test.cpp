// Config file parser: values land on the config, each error names its line.

#include "check.hpp"
#include "Config.hpp"
#include "ConfigFile.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string parse(const std::string& text, JitterConfig& config) {
    std::istringstream input(text);
    return parseJitterConfig(input, "jitter.conf", config).value_or("");
}

void fullFile() {
    JitterConfig config;
    const std::string error = parse(
        "[jitter]\n"
        "depthLevelsChunks = 1, 3\nstartLevel = 0\ninboxChunks = 11\nstoreChunks = 22\nresyncChunks = 33\n"
        "growLateEvents = 4\ngrowLateRunChunks = 5\ngrowWindowMs = 6\nshrinkHoldMs = 7\n"
        "shrinkMarginChunks = 0\nshrinkAllowedLost = 9\ndepthSmoothingPulls = 10\n"
        "adjustDeadbandSamples = 12\nadjustEveryPulls = 13\nmarginFromChunks = 14\nmaxHoleChunks = 15\n",
        config);
    CHECK(error.empty());
    CHECK((config.depthLevelsChunks == std::vector<std::uint32_t>{1, 3}));
    CHECK(config.startLevel == 0 && config.inboxChunks == 11 && config.storeChunks == 22);
    CHECK(config.resyncChunks == 33 && config.growLateEvents == 4 && config.growLateRunChunks == 5);
    CHECK(config.growWindowMs == 6 && config.shrinkHoldMs == 7 && config.shrinkMarginChunks == 0);
    CHECK(config.shrinkAllowedLost == 9 && config.depthSmoothingPulls == 10);
    CHECK(config.adjustDeadbandSamples == 12 && config.adjustEveryPulls == 13);
    CHECK(config.marginFromChunks == 14 && config.maxHoleChunks == 15);
}

void partialFileKeepsDefaults() {
    JitterConfig config;
    CHECK(parse("[jitter]\nstoreChunks = 128\n", config).empty());
    CHECK(config.storeChunks == 128);
    config.storeChunks = JitterConfig{}.storeChunks;
    CHECK(config.inboxChunks == JitterConfig{}.inboxChunks);
    CHECK(config.depthLevelsChunks == JitterConfig{}.depthLevelsChunks);
    CHECK(config.maxHoleChunks == 8);
    // Values already on the passed-in config stay too.
    JitterConfig tuned;
    tuned.growWindowMs = 77;
    CHECK(parse("", tuned).empty());
    CHECK(tuned.growWindowMs == 77);
}

void commentsAndWhitespace() {
    JitterConfig config;
    CHECK(parse("# top\n\n   \n  [ jitter ]  \n\t# indented\n\t startLevel\t=   2  \r\ninboxChunks=9\n", config).empty());
    CHECK(config.startLevel == 2 && config.inboxChunks == 9);
}

void levelsList() {
    JitterConfig config;
    CHECK(parse("[jitter]\ndepthLevelsChunks = 2, 4,10 ,  40\n", config).empty());
    CHECK((config.depthLevelsChunks == std::vector<std::uint32_t>{2, 4, 10, 40}));
    CHECK(parse("[jitter]\ndepthLevelsChunks = 7\n", config).empty());
    CHECK((config.depthLevelsChunks == std::vector<std::uint32_t>{7}));
    CHECK(parse("[jitter]\ndepthLevelsChunks = 2,,4\n", config) ==
          "jitter.conf:2: bad number list '2,,4' for 'depthLevelsChunks'");
    CHECK(parse("[jitter]\ndepthLevelsChunks = 2, 4,\n", config) ==
          "jitter.conf:2: bad number list '2, 4,' for 'depthLevelsChunks'");
    CHECK(parse("[jitter]\ndepthLevelsChunks = 2, x\n", config) ==
          "jitter.conf:2: bad number list '2, x' for 'depthLevelsChunks'");
}

void errors() {
    JitterConfig config;
    CHECK(parse("[jitter]\n\nfoo = 1\n", config) == "jitter.conf:3: unknown key 'foo'");
    CHECK(parse("# c\nstartLevel = 1\n", config) == "jitter.conf:2: key 'startLevel' outside a section");
    CHECK(parse("[jitter]\nstartLevel = abc\n", config) == "jitter.conf:2: bad number 'abc' for 'startLevel'");
    CHECK(parse("[jitter]\nstartLevel = -1\n", config) == "jitter.conf:2: bad number '-1' for 'startLevel'");
    CHECK(parse("[jitter]\nstartLevel = 4294967296\n", config) ==
          "jitter.conf:2: bad number '4294967296' for 'startLevel'");
    CHECK(parse("[jitter]\nstartLevel = 4294967295\n", config).empty());
    CHECK(parse("[jitter]\nstartLevel =\n", config) == "jitter.conf:2: empty value for 'startLevel'");
    CHECK(parse("[jitter]\ndepthLevelsChunks =   \n", config) == "jitter.conf:2: empty value for 'depthLevelsChunks'");
    CHECK(parse("[jitter]\nstartLevel\n", config) == "jitter.conf:2: malformed line");
    CHECK(parse("[jitter]\n= 3\n", config) == "jitter.conf:2: malformed line");
    CHECK(parse("[jitter\n", config) == "jitter.conf:1: malformed line");
    CHECK(parse("\n[audio]\n", config) == "jitter.conf:2: unknown section 'audio'");
}

void missingFile() {
    JitterConfig config;
    CHECK(loadJitterConfig("/no/such/dir/jitter.conf", config) ==
          std::optional<std::string>{"/no/such/dir/jitter.conf: cannot open file"});
}

void loadedConfigIsValidated() {
    JitterConfig config;
    CHECK(parse("[jitter]\nstoreChunks = 100\nmaxHoleChunks = 50\n", config).empty());
    CHECK(!validate(config));
    config = {};
    CHECK(parse("[jitter]\nmaxHoleChunks = 1000\n", config).empty());
    CHECK(validate(config).value_or("") == "jitter maxHoleChunks must be <= storeChunks");
    config = {};
    CHECK(parse("[jitter]\ndepthLevelsChunks = 4, 2\n", config).empty());
    CHECK(validate(config));
}

void exampleFileIsDefaults() {
    JitterConfig config;
    const auto error = loadJitterConfig(std::string(INTERKOM_SOURCE_DIR) + "/config/jitter.conf", config);
    CHECK(!error);
    CHECK(!validate(config));
    const JitterConfig defaults;
    CHECK(config.depthLevelsChunks == defaults.depthLevelsChunks);
    CHECK(config.startLevel == defaults.startLevel && config.inboxChunks == defaults.inboxChunks);
    CHECK(config.storeChunks == defaults.storeChunks && config.resyncChunks == defaults.resyncChunks);
    CHECK(config.growLateEvents == defaults.growLateEvents && config.growLateRunChunks == defaults.growLateRunChunks);
    CHECK(config.growWindowMs == defaults.growWindowMs && config.shrinkHoldMs == defaults.shrinkHoldMs);
    CHECK(config.shrinkMarginChunks == defaults.shrinkMarginChunks);
    CHECK(config.shrinkAllowedLost == defaults.shrinkAllowedLost);
    CHECK(config.depthSmoothingPulls == defaults.depthSmoothingPulls);
    CHECK(config.adjustDeadbandSamples == defaults.adjustDeadbandSamples);
    CHECK(config.adjustEveryPulls == defaults.adjustEveryPulls);
    CHECK(config.marginFromChunks == defaults.marginFromChunks && config.maxHoleChunks == defaults.maxHoleChunks);
}

} // namespace

int main() {
    fullFile();
    partialFileKeepsDefaults();
    commentsAndWhitespace();
    levelsList();
    errors();
    missingFile();
    loadedConfigIsValidated();
    exampleFileIsDefaults();
    std::cout << "config_file: all passed\n";
    return 0;
}
