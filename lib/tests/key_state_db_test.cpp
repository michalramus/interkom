// state.hcl v2: key state defaults, adhoc keys, writes, clean-up and error handling.

#include "check.hpp"
#include "state/KeyStateDb.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace v2;

namespace {

namespace fs = std::filesystem;

using ErrorKind = KeyStateError::Kind;

const char* const kUuidStranger = "33333333-3333-4333-8333-333333333333";

const std::string kConfigText = R"(group "Stage" {}
group "FOH" {}
group "Cam" {}
client "Anna" {
  id = "11111111-1111-4111-8111-111111111111"
  key "Stage" {
    autoJoin = true
  }
  key "FOH" {
    autoJoin = false
  }
  key "Ben" {
    autoJoin = false
  }
}
client "Ben" {
  id = "22222222-2222-4222-8222-222222222222"
}
client "Cleo" {
  id = "44444444-4444-4444-8444-444444444444"
}
)";

bool hasText(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

ServerSettings parseSettings(const std::string& text) {
    ServerLoadResult result = ServerConfigFile::parse(text, "server.hcl");
    if (!result.isOk()) {
        std::cerr << *result.error << "\n";
    }
    CHECK(result.isOk());
    CHECK(!validate(*result.settings));
    return std::move(*result.settings);
}

// A fresh path in the temp directory, removed with the object.
struct TempFile {
    fs::path path;
    TempFile() {
        static int counter = 0;
        path = fs::temp_directory_path() /
               ("interkom_key_state_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
                std::to_string(counter++) + ".hcl");
    }
    ~TempFile() {
        std::error_code ignored;
        fs::remove(path, ignored);
    }
    std::string str() const { return path.string(); }
};

void writeText(const fs::path& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary);
    output << text;
}

std::string readText(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

KeyStateDb loadOk(const std::string& path) {
    KeyStateLoadResult loaded = KeyStateDb::loadFile(path);
    if (!loaded.isOk()) {
        std::cerr << "load failed: " << *loaded.error << "\n";
    }
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

ClientKey makeKey(std::string target, TargetKind kind, bool hear, bool talk, int volume, bool isAdhoc, bool autoJoin = false,
                  bool autoTalk = false) {
    return {std::move(target), kind, hear, talk, volume, isAdhoc, autoJoin, autoTalk};
}

std::vector<std::string> getTargets(const std::vector<ClientKey>& keys) {
    std::vector<std::string> targets;
    for (const ClientKey& key : keys) targets.push_back(key.target);
    return targets;
}

void checkErrorKind(const std::optional<KeyStateError>& error, ErrorKind kind) {
    CHECK(error.has_value() && error->kind == kind && !error->message.empty());
}

void exampleFilesLoad() {
    ServerLoadResult config = ServerConfigFile::loadFile(std::string(INTERKOM_SOURCE_DIR) + "/config/server.hcl");
    CHECK(config.isOk() && !validate(*config.settings));
    KeyStateDb db = loadOk(std::string(INTERKOM_SOURCE_DIR) + "/config/state.hcl");
    const std::vector<ClientKey> keys = db.getKeys(*config.settings, "Anna");
    CHECK((getTargets(keys) == std::vector<std::string>{"Stage", "FOH", "Ben", "Cam"}));
    CHECK(keys[3] == makeKey("Cam", TargetKind::Group, true, false, 80, true));
    CHECK(db.getUnknownClients().size() == 1);
    CHECK(hasText(describeKeyStateDb(db), "Anna"));
}

void defaultsComeFromConfig() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    const std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK(keys.size() == 3);
    CHECK(keys[0] == makeKey("Stage", TargetKind::Group, true, false, 100, false, true, false));
    CHECK(keys[1] == makeKey("FOH", TargetKind::Group, false, false, 100, false));
    CHECK(keys[2] == makeKey("Ben", TargetKind::Client, false, false, 100, false));
    CHECK(db.getKeys(settings, "Ben").empty());
    CHECK(db.getKeys(settings, "Nobody").empty());
    CHECK(getAdhocDefault(TargetKind::Group) == (KeyState{false, false, 100, true}));
    CHECK(getAdhocDefault(TargetKind::Client) == (KeyState{true, false, 100, true}));
    CHECK(!fs::exists(file.path));
}

void configuredKeyWritesRoundTrip() {
    TempFile file;
    writeText(file.path, "# live state\n");
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    CHECK(!db.setHear(settings, "Anna", "Stage", false));
    CHECK(db.hasAppliedLastWrite());
    CHECK(!db.setTalk(settings, "Anna", "Ben", true));
    CHECK(!db.setVolume(settings, "Anna", "FOH", 150));
    const std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK(keys[0] == makeKey("Stage", TargetKind::Group, false, false, 100, false, true, false));
    CHECK(keys[1] == makeKey("FOH", TargetKind::Group, false, false, 150, false));
    CHECK(keys[2] == makeKey("Ben", TargetKind::Client, false, true, 100, false));
    const std::string savedText = readText(file.path);
    CHECK(savedText.starts_with("# live state\n"));
    CHECK(hasText(savedText, "client \"Anna\" {\n  key \"Stage\" {\n    hear = false\n    talk = false\n    volume = 100\n  }\n"));
    CHECK(!hasText(savedText, "adhoc"));
    KeyStateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getKeys(settings, "Anna") == keys);
    CHECK((reloaded.getClientNames() == std::vector<std::string>{"Anna"}));
}

void adhocLifecycle() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    CHECK(!db.setHear(settings, "Anna", "Cleo", true));
    CHECK(!fs::exists(file.path));
    CHECK(!db.setHear(settings, "Anna", "Cam", true));
    CHECK(!db.setHear(settings, "Anna", "Cleo", false));
    CHECK(!db.setTalk(settings, "Ben", "Stage", true));
    CHECK(!db.setTalk(settings, "Ben", "Anna", true));
    std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK((getTargets(keys) == std::vector<std::string>{"Stage", "FOH", "Ben", "Cam", "Cleo"}));
    CHECK(keys[3] == makeKey("Cam", TargetKind::Group, true, false, 100, true));
    CHECK(keys[4] == makeKey("Cleo", TargetKind::Client, false, false, 100, true));
    CHECK(db.getKeys(settings, "Ben")[0] == makeKey("Stage", TargetKind::Group, false, true, 100, true));
    CHECK(db.getKeys(settings, "Ben")[1] == makeKey("Anna", TargetKind::Client, true, true, 100, true));
    CHECK(!db.setVolume(settings, "Anna", "Cam", 40));
    CHECK(db.getKeys(settings, "Anna")[3].volume == 40);
    CHECK(hasText(readText(file.path), "  key \"Cam\" {\n    hear = true\n    talk = false\n    volume = 40\n    adhoc = true\n  }\n"));
    KeyStateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getKeys(settings, "Anna") == db.getKeys(settings, "Anna"));

    CHECK(!db.setHear(settings, "Anna", "Cam", false));
    CHECK(!db.setHear(settings, "Anna", "Cleo", true));
    CHECK(db.getKeys(settings, "Anna").size() == 3);
    CHECK(!db.findStoredState("Anna", "Cam") && !db.findStoredState("Anna", "Cleo"));
    CHECK(!hasText(readText(file.path), "Cam"));
    checkErrorKind(db.setVolume(settings, "Anna", "Cam", 50), ErrorKind::NotFound);
    CHECK(!db.setTalk(settings, "Anna", "Cam", false));
    CHECK(!db.findStoredState("Anna", "Cam"));
}

void stopAllTalkCoversEveryKey() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    CHECK(!db.setTalk(settings, "Anna", "Stage", true));
    CHECK(!db.setTalk(settings, "Anna", "Cam", true));
    CHECK(!db.setHear(settings, "Anna", "FOH", true));
    CHECK(!db.stopAllTalk(settings, "Anna"));
    const std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK((getTargets(keys) == std::vector<std::string>{"Stage", "FOH", "Ben"}));
    for (const ClientKey& key : keys) CHECK(!key.talk);
    CHECK(keys[1].hear);
    checkErrorKind(db.stopAllTalk(settings, "Nobody"), ErrorKind::NotFound);
}

void invalidRequestsChangeNothing() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    checkErrorKind(db.setHear(settings, "Nobody", "Stage", true), ErrorKind::NotFound);
    checkErrorKind(db.setHear(settings, "Anna", "Nope", true), ErrorKind::NotFound);
    checkErrorKind(db.setTalk(settings, "Anna", "Anna", true), ErrorKind::InvalidArgument);
    checkErrorKind(db.setVolume(settings, "Anna", "Stage", 201), ErrorKind::InvalidArgument);
    checkErrorKind(db.setVolume(settings, "Anna", "Stage", -1), ErrorKind::InvalidArgument);
    CHECK(!db.hasAppliedLastWrite());
    CHECK(db.getClientNames().empty());
    CHECK(!fs::exists(file.path));
}

void demoteKeepsChangedState() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    CHECK(!db.setHear(settings, "Anna", "Cam", true));
    CHECK(!db.setHear(settings, "Anna", "Ben", true));
    // Stage keeps autoJoin hear 1, which differs from a group's adhoc default.
    CHECK(!db.demoteKey(settings, "Anna", "Stage"));
    CHECK(db.findStoredState("Anna", "Stage") == (KeyState{true, false, 100, true}));
    // FOH has no entry and equals the group default; Ben hear 1 equals the client default.
    CHECK(!db.demoteKey(settings, "Anna", "FOH"));
    CHECK(!db.demoteKey(settings, "Anna", "Ben"));
    CHECK(!db.findStoredState("Anna", "FOH") && !db.findStoredState("Anna", "Ben"));
    checkErrorKind(db.demoteKey(settings, "Anna", "Cam"), ErrorKind::NotFound);

    std::string reducedText = kConfigText;
    reducedText.erase(reducedText.find("  key \"Stage\""), std::string("  key \"Stage\" {\n    autoJoin = true\n  }\n").size());
    reducedText.erase(reducedText.find("  key \"FOH\" {\n    autoJoin = false\n  }\n"), std::string("  key \"FOH\" {\n    autoJoin = false\n  }\n").size());
    reducedText.erase(reducedText.find("  key \"Ben\" {\n    autoJoin = false\n  }\n"), std::string("  key \"Ben\" {\n    autoJoin = false\n  }\n").size());
    const ServerSettings reducedSettings = parseSettings(reducedText);
    CHECK(!db.cleanUp(reducedSettings));
    const std::vector<ClientKey> keys = db.getKeys(reducedSettings, "Anna");
    CHECK((getTargets(keys) == std::vector<std::string>{"Cam", "Stage"}));
    CHECK(keys[1] == makeKey("Stage", TargetKind::Group, true, false, 100, true));
    KeyStateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getKeys(reducedSettings, "Anna") == keys);
}

void missingAttributesFallBack() {
    TempFile file;
    writeText(file.path, R"(client "Anna" {
  key "Stage" {
    volume = 90
  }
  key "Ben" {
    hear = false
  }
  key "Cam" {
    adhoc = true
  }
  key "Cleo" {
    adhoc = true
    volume = 50
  }
}
)");
    const ServerSettings settings = parseSettings(R"(group "Stage" {}
group "Cam" {}
client "Anna" {
  id = "11111111-1111-4111-8111-111111111111"
  key "Stage" {
    autoTalk = true
  }
  key "Ben" {
    autoTalk = true
  }
}
client "Ben" {
  id = "22222222-2222-4222-8222-222222222222"
}
client "Cleo" {
  id = "44444444-4444-4444-8444-444444444444"
}
)");
    KeyStateDb db = loadOk(file.str());
    const std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK(keys.size() == 4);
    CHECK(keys[0] == makeKey("Stage", TargetKind::Group, true, true, 90, false, true, true));
    CHECK(keys[1] == makeKey("Ben", TargetKind::Client, false, true, 100, false, true, true));
    CHECK(keys[2] == makeKey("Cam", TargetKind::Group, false, false, 100, true));
    CHECK(keys[3] == makeKey("Cleo", TargetKind::Client, true, false, 50, true));
    // A change keeps the other attribute's fallback.
    CHECK(!db.setHear(settings, "Anna", "Stage", false));
    CHECK(db.getKeys(settings, "Anna")[0].talk);
    CHECK(hasText(readText(file.path), "key \"Stage\" {\n    volume = 90\n    hear = false\n"));
}

void removeKeyEditsConfigFirst() {
    TempFile configFile;
    TempFile stateFile;
    writeText(configFile.path, kConfigText);
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(stateFile.str());
    CHECK(!db.setHear(settings, "Anna", "Stage", false));
    const std::string stateBefore = readText(stateFile.path);

    const DocumentSaveFunction failingSave = [](const hcl::HclDocument&, const std::string&) {
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "disk full", 0, false});
    };
    KeyRemoval failed = removeConfigKeyKeepingState(db, configFile.str(), "Anna", "Stage", failingSave);
    CHECK(failed.configEdit.status == KeyEditResult::Status::WriteFailed && !failed.stateError);
    CHECK(readText(configFile.path) == kConfigText && readText(stateFile.path) == stateBefore);
    CHECK(db.findStoredState("Anna", "Stage") == (KeyState{false, false, 100, false}));

    KeyRemoval removed = removeConfigKeyKeepingState(db, configFile.str(), "Anna", "Stage");
    CHECK(removed.configEdit.isOk() && !removed.stateError);
    CHECK(!hasText(readText(configFile.path), "key \"Stage\""));
    // Stage was hear false, the group adhoc default; nothing is kept.
    CHECK(!db.findStoredState("Anna", "Stage"));

    KeyRemoval keptState = removeConfigKeyKeepingState(db, configFile.str(), "Anna", "Ben");
    CHECK(keptState.configEdit.isOk());
    // Ben was hear false, unlike the client adhoc default; it stays as an adhoc key.
    CHECK(db.findStoredState("Anna", "Ben") == (KeyState{false, false, 100, true}));
    KeyRemoval missing = removeConfigKeyKeepingState(db, configFile.str(), "Anna", "Stage");
    CHECK(missing.configEdit.status == KeyEditResult::Status::NotFound);
}

void cleanUpFollowsConfig() {
    TempFile file;
    writeText(file.path, std::string(R"(# kept comment
client "Anna" {
  key "Stage" {
    hear = false
    talk = false
    volume = 90
  }
  key "Gone" {
    hear = true
    adhoc = true
  }
  key "Ben" {
    hear = false
  }
  key "Cam" {
    hear = true
    talk = true
    volume = 70
    adhoc = true
  }
  key "Cleo" {
    hear = false
    adhoc = true
  }
}
client "Old" {
  key "Stage" {
    hear = true
  }
}
unknown "11111111-1111-4111-8111-111111111111" {
  firstSeen = "2026-12-28T20:15:00Z"
  lastSeen = "2026-12-28T20:15:00Z"
  link = "wifi"
  type = "desktop"
}
unknown ")") + kUuidStranger + R"(" {
  firstSeen = "2026-12-28T20:15:00Z"
  lastSeen = "2026-12-28T20:15:00Z"
  link = "wifi"
  type = "desktop"
}
)");
    std::string configText = kConfigText;
    configText.replace(configText.find("  key \"Ben\" {\n    autoJoin = false\n  }\n"), std::string("  key \"Ben\" {\n    autoJoin = false\n  }\n").size(), "  key \"Cam\" {\n    autoJoin = false\n  }\n");
    const ServerSettings settings = parseSettings(configText);
    KeyStateDb db = loadOk(file.str());
    CHECK(!db.cleanUp(settings));
    CHECK(db.hasAppliedLastWrite());
    const std::vector<ClientKey> keys = db.getKeys(settings, "Anna");
    CHECK((getTargets(keys) == std::vector<std::string>{"Stage", "FOH", "Cam", "Cleo"}));
    CHECK(keys[0].volume == 90);
    CHECK(keys[2] == makeKey("Cam", TargetKind::Group, true, true, 70, false));
    CHECK(keys[3] == makeKey("Cleo", TargetKind::Client, false, false, 100, true));
    CHECK(!db.findStoredState("Anna", "Gone") && !db.findStoredState("Anna", "Ben"));
    CHECK((db.getClientNames() == std::vector<std::string>{"Anna"}));
    CHECK(db.getUnknownClients().size() == 1 && db.getUnknownClients().count(kUuidStranger) == 1);
    const std::string savedText = readText(file.path);
    CHECK(savedText.starts_with("# kept comment\n"));
    CHECK(!hasText(savedText, "Old") && !hasText(savedText, "Gone"));
    CHECK(hasText(savedText, "  key \"Cam\" {\n    hear = true\n    talk = true\n    volume = 70\n  }\n"));
    CHECK(!db.cleanUp(settings));
    CHECK(!db.hasAppliedLastWrite());
}

void strictParseErrors() {
    const auto getError = [](const std::string& text) {
        KeyStateLoadResult loaded = KeyStateDb::parse(text, "state.hcl");
        return loaded.isOk() ? std::string() : *loaded.error;
    };
    CHECK(getError("client \"Anna\" {\n  key \"Stage\" {\n    mute = true\n  }\n}\n") ==
          "state.hcl:3: unknown attribute 'mute' in client \"Anna\" key \"Stage\"");
    CHECK(getError("client \"Anna\" {\n  key \"Stage\" {\n    volume = 300\n  }\n}\n") ==
          "state.hcl:3: attribute 'volume' must be 0 to 200");
    CHECK(getError("client \"Anna\" {\n  key \"Stage\" {}\n  key \"Stage\" {}\n}\n") ==
          "state.hcl:3: duplicate key \"Stage\" in client \"Anna\"");
    CHECK(getError("client \"Anna\" {}\nclient \"Anna\" {}\n") == "state.hcl:2: duplicate client \"Anna\"");
    CHECK(getError("client {}\n") == "state.hcl:1: block 'client' needs exactly one label");
    CHECK(getError("client \"Anna\" {\n  group \"x\" {}\n}\n") == "state.hcl:2: unknown block 'group' in client \"Anna\"");
    CHECK(getError("client \"Anna\" {\n  key \"Stage\" {\n    adhoc = 1\n  }\n}\n") ==
          "state.hcl:3: attribute 'adhoc' must be true or false");
    CHECK(getError("other {}\n") == "state.hcl:1: unknown block 'other'");
    CHECK(hasText(getError("client \"Anna\" {"), "state.hcl:1"));
}

void saveFailureKeepsMemory() {
    TempFile file;
    const ServerSettings settings = parseSettings(kConfigText);
    KeyStateDb db = loadOk(file.str());
    db.setSaveFunction([](const hcl::HclDocument&, const std::string&) {
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "disk full", 0, false});
    });
    const auto error = db.setHear(settings, "Anna", "Cam", true);
    checkErrorKind(error, ErrorKind::WriteFailed);
    CHECK(hasText(error->message, "disk full"));
    CHECK(!db.hasAppliedLastWrite());
    CHECK(db.getKeys(settings, "Anna").size() == 3);
    CHECK(db.recordUnknownClient(kUuidStranger, "wifi", "desktop", StateTime{}).has_value());
    CHECK(db.getUnknownClients().empty());

    db.setSaveFunction([](const hcl::HclDocument& document, const std::string& path) {
        CHECK(!document.saveFile(path));
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "directory sync failed", 0, true});
    });
    const auto replacedError = db.setHear(settings, "Anna", "Cam", true);
    checkErrorKind(replacedError, ErrorKind::WriteFailed);
    CHECK(db.hasAppliedLastWrite());
    CHECK(db.getKeys(settings, "Anna").size() == 4);
    CHECK(hasText(readText(file.path), "Cam"));
}

void unknownClientsAreRecorded() {
    TempFile file;
    KeyStateDb db = loadOk(file.str());
    const StateTime firstTime{std::chrono::seconds(1798488900)};
    const std::string strangerId = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
    CHECK(!db.recordUnknownClient("AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA", "wifi", "desktop", firstTime));
    CHECK(!db.recordUnknownClient(strangerId, "ethernet", "hardware", firstTime + std::chrono::seconds(63)));
    const UnknownClientState& state = db.getUnknownClients().at(strangerId);
    CHECK(state.firstSeen == "2026-12-28T20:15:00Z" && state.lastSeen == "2026-12-28T20:16:03Z");
    CHECK(state.link == "ethernet" && state.type == "hardware");
    KeyStateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getUnknownClients() == db.getUnknownClients());
    CHECK(!db.removeUnknownClient(strangerId));
    CHECK(db.getUnknownClients().empty() && !hasText(readText(file.path), "unknown"));
}

} // namespace

int main() {
    exampleFilesLoad();
    defaultsComeFromConfig();
    configuredKeyWritesRoundTrip();
    adhocLifecycle();
    stopAllTalkCoversEveryKey();
    invalidRequestsChangeNothing();
    demoteKeepsChangedState();
    missingAttributesFallBack();
    removeKeyEditsConfigFirst();
    cleanUpFollowsConfig();
    strictParseErrors();
    saveFailureKeepsMemory();
    unknownClientsAreRecorded();
    std::printf("key state db tests passed\n");
    return 0;
}
