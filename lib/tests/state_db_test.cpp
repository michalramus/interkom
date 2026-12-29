// State DB loading, writing, clean-up and error handling.

#include "check.hpp"
#include "state/StateDb.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

const char* const kUuidAnna = "11111111-1111-4111-8111-111111111111";
const char* const kUuidBen = "22222222-2222-4222-8222-222222222222";
const char* const kUuidStranger = "33333333-3333-4333-8333-333333333333";

const std::string kFullText = R"(# live state
client "11111111-1111-4111-8111-111111111111" {
  group "stage" {
    mute   = true
    deaf   = false
    volume = 150
  }
  # crew group
  group "crew" {
    mute   = false
    deaf   = true
    volume = 100
  }
}
unknown "33333333-3333-4333-8333-333333333333" {
  firstSeen = "2026-12-28T20:15:00Z"
  lastSeen  = "2026-12-28T20:16:03Z"
  link      = "wifi"
  type      = "desktop"
}
)";

// A fresh path in the temp directory, removed with the object.
struct TempFile {
    fs::path path;
    TempFile() {
        static int counter = 0;
        path = fs::temp_directory_path() /
               ("interkom_state_db_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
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

StateDb loadOk(const std::string& path) {
    StateLoadResult loaded = StateDb::loadFile(path);
    if (!loaded.isOk()) {
        std::cerr << "load failed: " << *loaded.error << "\n";
    }
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

std::string loadError(const std::string& text) {
    StateLoadResult loaded = StateDb::parse(text, "state.hcl");
    CHECK(!loaded.isOk());
    return *loaded.error;
}

bool hasText(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

const StateTime kTime0 = StateTime(std::chrono::seconds(1798488900)); // 2026-12-28T20:15:00Z

void testMissingFileIsEmpty() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(db.getClientStates(kUuidAnna).empty());
    CHECK(db.getUnknownClients().empty());
    const GroupState defaults = db.getGroupState(kUuidAnna, "stage");
    CHECK(!defaults.mute && !defaults.deaf && defaults.volume == 100);
    CHECK(!fs::exists(file.path));
}

void testLoadFullExample() {
    TempFile file;
    writeText(file.path, kFullText);
    StateDb db = loadOk(file.str());
    const GroupState stage = db.getGroupState(kUuidAnna, "stage");
    CHECK(stage.mute && !stage.deaf && stage.volume == 150);
    const GroupState crew = db.getGroupState(kUuidAnna, "crew");
    CHECK(!crew.mute && crew.deaf && crew.volume == 100);
    CHECK(db.getClientStates(kUuidAnna).size() == 2);
    CHECK(db.getGroupState(kUuidBen, "stage") == GroupState{});
    CHECK(db.getUnknownClients().size() == 1);
    const UnknownClientState& stranger = db.getUnknownClients().at(kUuidStranger);
    CHECK(stranger.firstSeen == "2026-12-28T20:15:00Z");
    CHECK(stranger.lastSeen == "2026-12-28T20:16:03Z");
    CHECK(stranger.link == "wifi" && stranger.type == "desktop");
}

void testFormatIsoUtc() {
    CHECK(formatIsoUtc(kTime0) == "2026-12-28T20:15:00Z");
    CHECK(formatIsoUtc(StateTime{}) == "1970-01-01T00:00:00Z");
    CHECK(formatIsoUtc(StateTime(std::chrono::seconds(951782400 + 86399))) == "2000-02-29T23:59:59Z");
}

void testSetMutePerGroupPersists() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(!db.setMute(kUuidAnna, "stage", true, {"stage", "crew"}));
    CHECK(db.getGroupState(kUuidAnna, "stage").mute);
    CHECK(!db.getGroupState(kUuidAnna, "crew").mute);
    StateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getGroupState(kUuidAnna, "stage").mute);
    CHECK(reloaded.getClientStates(kUuidAnna).size() == 1);
}

void testSetDeafAllGroups() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(!db.setDeaf(kUuidAnna, std::nullopt, true, {"stage", "crew"}));
    StateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getGroupState(kUuidAnna, "stage").deaf);
    CHECK(reloaded.getGroupState(kUuidAnna, "crew").deaf);
    CHECK(reloaded.getClientStates(kUuidAnna).size() == 2);
    CHECK(!db.setDeaf(kUuidAnna, "crew", false, {"stage", "crew"}));
    CHECK(!loadOk(file.str()).getGroupState(kUuidAnna, "crew").deaf);
}

void testSetVolumeRange() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(!db.setVolume(kUuidAnna, "stage", 0));
    CHECK(!db.setVolume(kUuidAnna, "stage", 200));
    CHECK(db.setVolume(kUuidAnna, "stage", 201).has_value());
    CHECK(db.setVolume(kUuidAnna, "stage", -1).has_value());
    CHECK(db.getGroupState(kUuidAnna, "stage").volume == 200);
    CHECK(loadOk(file.str()).getGroupState(kUuidAnna, "stage").volume == 200);
}

void testChangeKeepsComments() {
    TempFile file;
    writeText(file.path, kFullText);
    StateDb db = loadOk(file.str());
    CHECK(!db.setVolume(kUuidAnna, "stage", 80));
    const std::string saved = readText(file.path);
    CHECK(hasText(saved, "# live state"));
    CHECK(hasText(saved, "# crew group"));
    CHECK(hasText(saved, "volume = 80"));
}

void testRecordUnknownClient() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(!db.recordUnknownClient(kUuidStranger, "wifi", "desktop", kTime0));
    CHECK(!db.recordUnknownClient(kUuidStranger, "ethernet", "mobile", kTime0 + std::chrono::seconds(63)));
    StateDb reloaded = loadOk(file.str());
    const UnknownClientState& stranger = reloaded.getUnknownClients().at(kUuidStranger);
    CHECK(stranger.firstSeen == "2026-12-28T20:15:00Z");
    CHECK(stranger.lastSeen == "2026-12-28T20:16:03Z");
    CHECK(stranger.link == "ethernet" && stranger.type == "mobile");
    CHECK(!reloaded.removeUnknownClient(kUuidStranger));
    CHECK(loadOk(file.str()).getUnknownClients().empty());
}

ServerSettings makeSettings() {
    ServerSettings settings;
    ClientEntry anna;
    anna.id = kUuidAnna;
    settings.clients.push_back(anna);
    GroupEntry stage;
    stage.id = "stage";
    stage.members = {kUuidAnna};
    settings.groups.push_back(stage);
    return settings;
}

void testCleanUp() {
    TempFile file;
    writeText(file.path, kFullText + R"(client "22222222-2222-4222-8222-222222222222" {
  group "stage" {
    mute   = true
    deaf   = false
    volume = 100
  }
}
)");
    StateDb db = loadOk(file.str());
    CHECK(!db.cleanUp(makeSettings()));
    CHECK(db.getClientStates(kUuidBen).empty());
    CHECK(db.getClientStates(kUuidAnna).size() == 1);
    CHECK(db.getGroupState(kUuidAnna, "stage").volume == 150);
    CHECK(db.getUnknownClients().size() == 1);

    ServerSettings withStranger = makeSettings();
    ClientEntry stranger;
    stranger.id = kUuidStranger;
    withStranger.clients.push_back(stranger);
    CHECK(!db.cleanUp(withStranger));
    CHECK(db.getUnknownClients().empty());

    StateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getClientStates(kUuidBen).empty());
    CHECK(reloaded.getClientStates(kUuidAnna).size() == 1);
    CHECK(reloaded.getUnknownClients().empty());
    CHECK(hasText(readText(file.path), "# live state"));
}

void testCleanUpWithoutChangeDoesNotWrite() {
    TempFile file;
    ServerSettings settings = makeSettings();
    StateDb db = loadOk(file.str());
    CHECK(!db.cleanUp(settings));
    CHECK(!fs::exists(file.path));
}

void testStrictErrors() {
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n    mute = 1\n  }\n}\n"), "state.hcl:3:"));
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n    volume = 201\n  }\n}\n"), "state.hcl:3:"));
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n    bogus = 1\n  }\n}\n"), "state.hcl:3:"));
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n    mute = true\n    mute = false\n  }\n}\n"), "state.hcl:4:"));
    CHECK(hasText(loadError("client \"a\" {\n}\nclient \"A\" {\n}\n"), "state.hcl:3:"));
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n  }\n  group \"g\" {\n  }\n}\n"), "state.hcl:4:"));
    CHECK(hasText(loadError("other \"a\" {\n}\n"), "state.hcl:1:"));
    CHECK(hasText(loadError("client \"a\" {\n  name = \"x\"\n}\n"), "state.hcl:2:"));
    CHECK(hasText(loadError("unknown \"a\" {\n  link = 3\n}\n"), "state.hcl:2:"));
    CHECK(hasText(loadError("client \"a\" {\n  group \"g\" {\n    mute = \n"), "state.hcl:"));
    TempFile file;
    writeText(file.path, "client \"a\" {\n  group \"g\" {\n    volume = 999\n  }\n}\n");
    StateLoadResult loaded = StateDb::loadFile(file.str());
    CHECK(!loaded.isOk() && hasText(*loaded.error, file.str() + ":3:"));
}

void testFailedSaveKeepsMemory() {
    TempFile base;
    const fs::path missingDir = base.path.string() + "_dir";
    StateDb db = loadOk((missingDir / "state.hcl").string());
    CHECK(db.setMute(kUuidAnna, "stage", true, {"stage"}).has_value());
    CHECK(!db.getGroupState(kUuidAnna, "stage").mute);
    CHECK(db.setVolume(kUuidAnna, "stage", 50).has_value());
    CHECK(db.getGroupState(kUuidAnna, "stage").volume == 100);
    CHECK(db.recordUnknownClient(kUuidStranger, "wifi", "desktop", kTime0).has_value());
    CHECK(db.getUnknownClients().empty());
    CHECK(!fs::exists(missingDir));
}

void testIdsLowercased() {
    TempFile file;
    writeText(file.path, "client \"AAAAAAAA-1111-4111-8111-111111111111\" {\n  group \"g\" {\n    mute = true\n  }\n}\n");
    StateDb db = loadOk(file.str());
    CHECK(db.getGroupState("aaaaaaaa-1111-4111-8111-111111111111", "g").mute);
    CHECK(db.getGroupState("AAAAAAAA-1111-4111-8111-111111111111", "g").mute);
    CHECK(!db.setVolume("AAAAAAAA-1111-4111-8111-111111111111", "g", 70));
    CHECK(db.getClientStates("aaaaaaaa-1111-4111-8111-111111111111").at("g").volume == 70);
    CHECK(!db.recordUnknownClient("BBBBBBBB-1111-4111-8111-111111111111", "wifi", "desktop", kTime0));
    CHECK(db.getUnknownClients().count("bbbbbbbb-1111-4111-8111-111111111111") == 1);
    CHECK(loadOk(file.str()).getGroupState("aaaaaaaa-1111-4111-8111-111111111111", "g").volume == 70);
}

void testDescribe() {
    TempFile file;
    writeText(file.path, kFullText);
    const std::string summary = describeStateDb(loadOk(file.str()));
    CHECK(hasText(summary, kUuidAnna));
    CHECK(hasText(summary, "stage"));
    CHECK(hasText(summary, "volume 150"));
    CHECK(hasText(summary, kUuidStranger));
}

void testExampleFile() {
    StateLoadResult loaded = StateDb::loadFile(std::string(INTERKOM_SOURCE_DIR) + "/lib/tests/data/state_v1.hcl");
    if (!loaded.isOk()) {
        std::cerr << *loaded.error << "\n";
    }
    CHECK(loaded.isOk());
}

} // namespace

void testSetFlagRequiresMembership() {
    TempFile file;
    StateDb db = loadOk(file.str());
    const auto error = db.setMute(kUuidAnna, "other", true, {"stage"});
    CHECK(error.has_value() && hasText(*error, "not a member"));
    CHECK(db.setDeaf(kUuidAnna, "other", true, {"stage"}).has_value());
    CHECK(db.getClientIds().empty());
    CHECK(!fs::exists(file.path));
}

void testGrouplessSetLeavesStateUntouched() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(!db.setMute(kUuidAnna, std::nullopt, true, {}));
    CHECK(db.getClientIds().empty());
    CHECK(!fs::exists(file.path));
}

void testEmptyClientBlockIsDropped() {
    TempFile file;
    writeText(file.path, std::string("client \"") + kUuidAnna + "\" {\n}\n");
    StateDb db = loadOk(file.str());
    CHECK(db.getClientIds().empty());
    CHECK(!db.cleanUp(makeSettings()));
    CHECK(!hasText(readText(file.path), kUuidAnna));
}

void testPathThroughFileIsMissing() {
    TempFile file;
    writeText(file.path, "x");
    StateLoadResult loaded = StateDb::loadFile((file.path / "state.hcl").string());
    CHECK(loaded.isOk());
    CHECK(loaded.db->getClientIds().empty());
}

#ifndef _WIN32
void testUnreadableDirectoryIsError() {
    if (::geteuid() == 0) {
        return;
    }
    TempFile base;
    const fs::path lockedDir = base.path.string() + "_locked";
    fs::create_directory(lockedDir);
    fs::permissions(lockedDir, fs::perms::none);
    StateLoadResult loaded = StateDb::loadFile((lockedDir / "state.hcl").string());
    fs::permissions(lockedDir, fs::perms::owner_all);
    fs::remove(lockedDir);
    CHECK(!loaded.isOk());
}
#endif

void testReplacedFileAdoptsSnapshot() {
    TempFile file;
    StateDb db = loadOk(file.str());
    db.setSaveFunction([](const hcl::HclDocument& document, const std::string& path) {
        std::optional<hcl::HclError> error = document.saveFile(path);
        CHECK(!error);
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "sync failed", 0, true});
    });
    const auto error = db.setVolume(kUuidAnna, "stage", 50);
    CHECK(error.has_value() && hasText(*error, "sync failed"));
    CHECK(db.getGroupState(kUuidAnna, "stage").volume == 50);
    db.setSaveFunction([](const hcl::HclDocument& document, const std::string& path) { return document.saveFile(path); });
    CHECK(db.setMute(kUuidAnna, "stage", true, {"stage"}) == std::nullopt);
    StateDb reloaded = loadOk(file.str());
    CHECK(reloaded.getGroupState(kUuidAnna, "stage").volume == 50);
    CHECK(reloaded.getGroupState(kUuidAnna, "stage").mute);
}

void testRejectedVolumeResetsAppliedFlag() {
    TempFile file;
    StateDb db = loadOk(file.str());
    CHECK(db.setVolume(kUuidAnna, "stage", 50) == std::nullopt);
    CHECK(db.hasAppliedLastWrite());
    CHECK(db.setVolume(kUuidAnna, "stage", 300).has_value());
    CHECK(!db.hasAppliedLastWrite());
}

int main() {
    testMissingFileIsEmpty();
    testLoadFullExample();
    testFormatIsoUtc();
    testSetMutePerGroupPersists();
    testSetDeafAllGroups();
    testSetVolumeRange();
    testChangeKeepsComments();
    testRecordUnknownClient();
    testCleanUp();
    testCleanUpWithoutChangeDoesNotWrite();
    testStrictErrors();
    testFailedSaveKeepsMemory();
    testIdsLowercased();
    testDescribe();
    testExampleFile();
    testSetFlagRequiresMembership();
    testGrouplessSetLeavesStateUntouched();
    testEmptyClientBlockIsDropped();
    testPathThroughFileIsMissing();
    testReplacedFileAdoptsSnapshot();
    testRejectedVolumeResetsAppliedFlag();
#ifndef _WIN32
    testUnreadableDirectoryIsError();
#endif
    std::cout << "state_db_test ok\n";
    return 0;
}
