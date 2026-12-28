// server.hcl loading, validation and the effective config of a client.

#include "check.hpp"
#include "config/ServerConfigFile.hpp"

#include <iostream>
#include <string>

namespace {

const char* const kUuidAnna = "11111111-1111-4111-8111-111111111111";
const char* const kUuidBen = "22222222-2222-4222-8222-222222222222";

const std::string kFullText = R"(# server config
server {
  domainId         = "studio-1"
  bindAddress      = "127.0.0.1"
  controlPort      = 7100
  rtpPort          = 5100
  dbPath           = "db/state.hcl"
  sessionTimeoutS  = 120
  pingIntervalMs   = 500
  statsIntervalS   = 2
  rtPriorityOffset = 5
}
audio {
  sampleRate     = 24000
  framesPerChunk = 64
}
jitter "ethernet" {
  storeChunks = 128
}
jitter "wifi" {
  depthLevelsChunks = [4, 8, 20, 60]
  storeChunks       = 512
  startLevel        = 2
}
client "11111111-1111-4111-8111-111111111111" {
  name = "Anna"
  link = "wifi"
  jitter {
    storeChunks = 64
  }
}
client "22222222-2222-4222-8222-222222222222" {
  name = "Ben"
}
group "stage" {
  name    = "Stage"
  members = ["11111111-1111-4111-8111-111111111111", "22222222-2222-4222-8222-222222222222"]
}
group "crew" {
  name    = "Crew"
  members = ["22222222-2222-4222-8222-222222222222"]
}
)";

ServerSettings loadOk(const std::string& text) {
    ServerLoadResult result = ServerConfigFile::parse(text, "server.hcl");
    if (!result.isOk()) {
        std::cerr << "load failed: " << *result.error << "\n";
    }
    CHECK(result.isOk());
    return *result.settings;
}

std::string loadError(const std::string& text) {
    ServerLoadResult result = ServerConfigFile::parse(text, "server.hcl");
    CHECK(!result.isOk());
    return *result.error;
}

std::string validateText(const std::string& text) {
    return validate(loadOk(text)).value_or("");
}

bool hasText(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

void fullFileIsParsed() {
    const ServerSettings settings = loadOk(kFullText);
    CHECK(settings.server.domainId == "studio-1" && settings.server.bindAddress == "127.0.0.1");
    CHECK(settings.server.controlPort == 7100 && settings.server.rtpPort == 5100);
    CHECK(settings.server.dbPath == "db/state.hcl" && settings.server.sessionTimeoutS == 120);
    CHECK(settings.server.pingIntervalMs == 500 && settings.server.statsIntervalS == 2);
    CHECK(settings.server.rtPriorityOffset == 5);
    CHECK(settings.audio.sampleRate == 24000 && settings.audio.framesPerChunk == 64);
    CHECK(settings.jitterProfiles.size() == 2);
    CHECK(settings.jitterProfiles.at("ethernet").storeChunks == 128);
    CHECK(settings.jitterProfiles.at("ethernet").inboxChunks == JitterConfig{}.inboxChunks);
    CHECK((settings.jitterProfiles.at("wifi").depthLevelsChunks == std::vector<std::uint32_t>{4, 8, 20, 60}));
    CHECK(settings.jitterProfiles.at("wifi").startLevel == 2);
    CHECK(settings.clients.size() == 2 && settings.clients[0].id == kUuidAnna);
    CHECK(settings.clients[0].name == "Anna" && settings.clients[0].link == "wifi");
    CHECK(!settings.clients[1].link.has_value());
    CHECK(settings.groups.size() == 2 && settings.groups[0].id == "stage" && settings.groups[0].name == "Stage");
    CHECK(settings.groups[0].members.size() == 2 && settings.groups[0].members[1] == kUuidBen);
    CHECK(!validate(settings).has_value());
}

void missingBlocksKeepDefaults() {
    const ServerSettings settings = loadOk("");
    CHECK(settings.server.controlPort == 7000 && settings.server.rtpPort == 5004);
    CHECK(settings.server.dbPath == "state.hcl" && settings.server.sessionTimeoutS == 300);
    CHECK(settings.audio.sampleRate == AudioConfig{}.sampleRate);
    CHECK(settings.jitterProfiles.empty() && settings.clients.empty() && settings.groups.empty());
    CHECK(settings.getJitterProfile("wifi").storeChunks == JitterConfig{}.storeChunks);
    CHECK(!validate(settings).has_value());
    const ServerSettings partial = loadOk("server {\n  controlPort = 7001\n}\n");
    CHECK(partial.server.controlPort == 7001 && partial.server.rtpPort == 5004);
}

void syntaxErrorKeepsLine() {
    CHECK(hasText(loadError("server {\n  controlPort = \n}\n"), "server.hcl:"));
}

void unknownNamesAreRejected() {
    CHECK(loadError("jitter \"wifi\" {\n  storeChunk = 1\n}\n") ==
          "server.hcl:2: unknown attribute 'storeChunk' in jitter \"wifi\"");
    CHECK(loadError("server {\n\n  port = 1\n}\n") == "server.hcl:3: unknown attribute 'port' in server");
    CHECK(loadError("\nfoo = 1\n") == "server.hcl:2: unknown attribute 'foo'");
    CHECK(loadError("server {}\nspeaker {}\n") == "server.hcl:2: unknown block 'speaker'");
    CHECK(loadError("server {\n  audio {}\n}\n") == "server.hcl:2: unknown block 'audio' in server");
    CHECK(loadError("client \"a\" {\n  jitter {\n    nope = 1\n  }\n}\n") ==
          "server.hcl:3: unknown attribute 'nope' in client \"a\" jitter");
}

void wrongTypesAreRejected() {
    CHECK(loadError("server {\n  controlPort = \"7000\"\n}\n") ==
          "server.hcl:2: attribute 'controlPort' must be a non-negative integer");
    CHECK(loadError("server {\n  controlPort = -1\n}\n") ==
          "server.hcl:2: attribute 'controlPort' must be a non-negative integer");
    CHECK(loadError("server {\n  domainId = 5\n}\n") == "server.hcl:2: attribute 'domainId' must be a string");
    CHECK(loadError("jitter \"wifi\" {\n  depthLevelsChunks = 4\n}\n") ==
          "server.hcl:2: attribute 'depthLevelsChunks' must be a list of non-negative integers");
    CHECK(loadError("group \"g\" {\n  members = [1]\n}\n") ==
          "server.hcl:2: attribute 'members' must be a list of strings");
    CHECK(loadError("client \"a\" {\n  jitter {\n    storeChunks = \"x\"\n  }\n}\n") ==
          "server.hcl:3: attribute 'storeChunks' must be a non-negative integer");
}

void blockShapeIsChecked() {
    CHECK(loadError("server {}\nserver {}\n") == "server.hcl:2: duplicate block 'server'");
    CHECK(loadError("client \"a\" {}\nclient \"a\" {}\n") == "server.hcl:2: duplicate client \"a\"");
    CHECK(loadError("group \"g\" {}\ngroup \"g\" {}\n") == "server.hcl:2: duplicate group \"g\"");
    CHECK(loadError("jitter \"wifi\" {}\njitter \"wifi\" {}\n") == "server.hcl:2: duplicate jitter \"wifi\"");
    CHECK(loadError("client {}\n") == "server.hcl:1: block 'client' needs exactly one label");
    CHECK(loadError("server \"x\" {}\n") == "server.hcl:1: block 'server' takes no label");
    CHECK(loadError("client \"a\" {\n  jitter {}\n  jitter {}\n}\n") ==
          "server.hcl:3: duplicate block 'jitter' in client \"a\"");
}

void validationErrorsHaveLines() {
    CHECK(validateText("server {\n  controlPort = 0\n}\n") ==
          "server.hcl:2: controlPort must be 1..65535");
    CHECK(validateText("server {\n  rtpPort = 70000\n}\n") == "server.hcl:2: rtpPort must be 1..65535");
    CHECK(validateText("server {\n  domainId = \"\"\n}\n") == "server.hcl:2: domainId must not be empty");
    CHECK(validateText("server {\n  dbPath = \"\"\n}\n") == "server.hcl:2: dbPath must not be empty");
    CHECK(validateText("server {\n  pingIntervalMs = 0\n}\n") == "server.hcl:2: pingIntervalMs must be > 0");
    CHECK(validateText("server {\n  sessionTimeoutS = 0\n}\n") == "server.hcl:2: sessionTimeoutS must be > 0");
    CHECK(hasText(validateText("server {\n  statsIntervalS = 0\n}\n"), "statsInterval must be > 0"));
    CHECK(hasText(validateText("server {\n  rtPriorityOffset = 99\n}\n"), "rtPriorityOffset must be <= 98"));
    CHECK(hasText(validateText("audio {\n  sampleRate = 0\n}\n"), "sampleRate must be > 0"));
    CHECK(hasText(validateText("jitter \"wifi\" {\n  storeChunks = 0\n}\n"), "jitter \"wifi\""));
    CHECK(hasText(validateText("jitter \"wifi\" {\n  storeChunks = 0\n}\n"), "storeChunks must be > 0"));
    CHECK(validateText("jitter \"lte\" {}\n") == "server.hcl:1: link of jitter \"lte\" must be ethernet or wifi");
    CHECK(validateText("client \"" + std::string(kUuidAnna) + "\" {\n  link = \"lte\"\n}\n") ==
          "server.hcl:2: link of client \"" + std::string(kUuidAnna) + "\" must be ethernet or wifi");
    CHECK(validateText("client \"\" {}\n") == "server.hcl:1: client id must not be empty");
    CHECK(validateText("client \"not-a-uuid\" {}\n") ==
          "server.hcl:1: client id \"not-a-uuid\" is not a UUID");
    CHECK(validateText("group \"\" {}\n") == "server.hcl:1: group id must not be empty");
    CHECK(validateText("group \"g\" {\n  members = [\"" + std::string(kUuidAnna) + "\"]\n}\n") ==
          "server.hcl:2: member \"" + std::string(kUuidAnna) + "\" of group \"g\" is not a known client");
    const std::string badOverride = "client \"" + std::string(kUuidAnna) + "\" {\n  jitter {\n    storeChunks = 0\n  }\n}\n";
    CHECK(hasText(validateText(badOverride), "client \"" + std::string(kUuidAnna) + "\""));
    CHECK(hasText(validateText(badOverride), "storeChunks must be > 0"));
}

void handBuiltSettingsValidateWithoutLines() {
    ServerSettings settings;
    settings.server.rtpPort = 0;
    CHECK(validate(settings) == "rtpPort must be 1..65535");
}

void resolveUsesProfileByReportedLink() {
    const ServerSettings settings = loadOk(kFullText);
    const EffectiveClientConfig wifi = resolveClientConfig(settings, kUuidBen, "wifi");
    CHECK(wifi.isKnown && wifi.name == "Ben");
    CHECK(wifi.jitter.storeChunks == 512 && wifi.jitter.startLevel == 2);
    const EffectiveClientConfig ethernet = resolveClientConfig(settings, kUuidBen, "ethernet");
    CHECK(ethernet.jitter.storeChunks == 128);
    const EffectiveClientConfig unreported = resolveClientConfig(settings, kUuidBen, "");
    CHECK(unreported.jitter.storeChunks == 128);
    CHECK(wifi.audio.sampleRate == 24000 && wifi.audio.framesPerChunk == 64 && wifi.pingIntervalMs == 500);
}

void forcedLinkBeatsReportedLink() {
    const ServerSettings settings = loadOk(kFullText);
    // Anna is forced to wifi, so the ethernet profile is not used.
    const EffectiveClientConfig anna = resolveClientConfig(settings, kUuidAnna, "ethernet");
    CHECK(anna.jitter.startLevel == 2);
    CHECK((anna.jitter.depthLevelsChunks == std::vector<std::uint32_t>{4, 8, 20, 60}));
}

void clientOverridesApplyOnProfile() {
    const ServerSettings settings = loadOk(kFullText);
    const EffectiveClientConfig anna = resolveClientConfig(settings, kUuidAnna, "ethernet");
    CHECK(anna.jitter.storeChunks == 64);    // override
    CHECK(anna.jitter.startLevel == 2);      // profile
    CHECK(anna.jitter.inboxChunks == JitterConfig{}.inboxChunks); // default
}

void resolveListsGroupsAndOtherClients() {
    const ServerSettings settings = loadOk(kFullText);
    const EffectiveClientConfig ben = resolveClientConfig(settings, kUuidBen, "ethernet");
    CHECK(ben.groups.size() == 2 && ben.groups[0].id == "stage" && ben.groups[0].name == "Stage");
    CHECK(ben.groups[1].id == "crew" && ben.groups[1].name == "Crew");
    CHECK(ben.clients.size() == 1 && ben.clients[0].id == kUuidAnna && ben.clients[0].name == "Anna");
    const EffectiveClientConfig anna = resolveClientConfig(settings, kUuidAnna, "ethernet");
    CHECK(anna.groups.size() == 1 && anna.groups[0].id == "stage");
}

void unknownClientGetsNothing() {
    const ServerSettings settings = loadOk(kFullText);
    const EffectiveClientConfig stranger =
        resolveClientConfig(settings, "99999999-9999-4999-8999-999999999999", "wifi");
    CHECK(!stranger.isKnown && stranger.name.empty());
    CHECK(stranger.groups.empty() && stranger.clients.empty());
    CHECK(stranger.jitter.storeChunks == 512); // the profile of the reported link
    CHECK(stranger.audio.sampleRate == 24000 && stranger.pingIntervalMs == 500);
}

void overridesAreCheckedAgainstEveryProfile() {
    const std::string text = "jitter \"wifi\" {\n  depthLevelsChunks = [4, 10]\n}\nclient \"" + std::string(kUuidAnna) +
                             "\" {\n  jitter {\n    startLevel = 3\n  }\n}\n";
    const std::string error = validateText(text);
    CHECK(hasText(error, kUuidAnna) && hasText(error, "wifi"));
    const std::string forcedEthernet = "jitter \"wifi\" {\n  depthLevelsChunks = [4, 10]\n}\nclient \"" +
                                       std::string(kUuidAnna) +
                                       "\" {\n  link = \"ethernet\"\n  jitter {\n    startLevel = 3\n  }\n}\n";
    CHECK(validateText(forcedEthernet).empty());
}

void unknownReportedLinkUsesEthernetProfile() {
    const ServerSettings settings = loadOk(kFullText);
    for (const char* link : {"WiFi", "lte", ""}) {
        CHECK(resolveClientConfig(settings, kUuidBen, link).jitter.storeChunks == 128);
        CHECK(resolveClientConfig(settings, "99999999-9999-4999-8999-999999999999", link).jitter.storeChunks == 128);
    }
}

void idsAreLowercased() {
    const std::string upperAnna = "11111111-AAAA-4111-8111-111111111111";
    const std::string lowerAnna = "11111111-aaaa-4111-8111-111111111111";
    const ServerSettings settings = loadOk("client \"" + upperAnna + "\" {\n  name = \"A\"\n}\ngroup \"g\" {\n  members = [\"" +
                                           upperAnna + "\"]\n}\n");
    CHECK(settings.clients[0].id == lowerAnna && settings.groups[0].members[0] == lowerAnna);
    CHECK(!validate(settings).has_value());
    CHECK(resolveClientConfig(settings, upperAnna, "").isKnown);
    CHECK(resolveClientConfig(settings, upperAnna, "").groups.size() == 1);
    const std::string error = loadError("client \"" + upperAnna + "\" {}\nclient \"" + lowerAnna + "\" {}\n");
    CHECK(hasText(error, "server.hcl:2: duplicate client"));
}

void duplicateAttributesAreRejected() {
    CHECK(loadError("server {\n  rtpPort = 1\n  rtpPort = 2\n}\n") == "server.hcl:3: duplicate attribute 'rtpPort'");
    CHECK(loadError("jitter \"wifi\" {\n  storeChunks = 1\n  storeChunks = 2\n}\n") ==
          "server.hcl:3: duplicate attribute 'storeChunks'");
    CHECK(loadError("client \"" + std::string(kUuidAnna) + "\" {\n  name = \"a\"\n  name = \"b\"\n}\n") ==
          "server.hcl:3: duplicate attribute 'name'");
    CHECK(loadError("client \"" + std::string(kUuidAnna) +
                    "\" {\n  jitter {\n    startLevel = 1\n    startLevel = 2\n  }\n}\n") ==
          "server.hcl:4: duplicate attribute 'startLevel'");
}

void dbPathIsRelativeToConfigDir() {
    ServerSettings settings;
    settings.configDir = "/etc/interkom";
    settings.server.dbPath = "state.hcl";
    CHECK(settings.getDbPath() == "/etc/interkom/state.hcl");
    settings.server.dbPath = "/var/state.hcl";
    CHECK(settings.getDbPath() == "/var/state.hcl");
    settings.configDir.clear();
    settings.server.dbPath = "state.hcl";
    CHECK(settings.getDbPath() == "state.hcl");
}

void loadFileSetsConfigDir() {
    ServerLoadResult missing = ServerConfigFile::loadFile(std::string(INTERKOM_SOURCE_DIR) + "/config/nope.hcl");
    CHECK(!missing.isOk() && hasText(*missing.error, "nope.hcl"));
}

void exampleFileLoadsAndValidates() {
    const std::string path = std::string(INTERKOM_SOURCE_DIR) + "/config/server.hcl";
    ServerLoadResult result = ServerConfigFile::loadFile(path);
    if (!result.isOk()) {
        std::cerr << *result.error << "\n";
    }
    CHECK(result.isOk());
    CHECK(!validate(*result.settings).has_value());
    CHECK(result.settings->configDir == std::string(INTERKOM_SOURCE_DIR) + "/config");
    CHECK(!result.settings->clients.empty() && !result.settings->groups.empty());
    CHECK(hasText(describeServerSettings(*result.settings), "ethernet"));
}

} // namespace

int main() {
    fullFileIsParsed();
    missingBlocksKeepDefaults();
    syntaxErrorKeepsLine();
    unknownNamesAreRejected();
    wrongTypesAreRejected();
    blockShapeIsChecked();
    validationErrorsHaveLines();
    handBuiltSettingsValidateWithoutLines();
    resolveUsesProfileByReportedLink();
    forcedLinkBeatsReportedLink();
    clientOverridesApplyOnProfile();
    resolveListsGroupsAndOtherClients();
    unknownClientGetsNothing();
    overridesAreCheckedAgainstEveryProfile();
    unknownReportedLinkUsesEthernetProfile();
    idsAreLowercased();
    duplicateAttributesAreRejected();
    dbPathIsRelativeToConfigDir();
    loadFileSetsConfigDir();
    exampleFileLoadsAndValidates();
    std::cout << "server_config_test ok\n";
}
