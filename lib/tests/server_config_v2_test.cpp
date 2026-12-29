// server.hcl v2: parsing, validation, worst-case frame sizes, client resolution and key edits.

#include "check.hpp"
#include "config/ServerConfigV2.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

using namespace v2;

namespace {

namespace fs = std::filesystem;

const char* const kUuidAnna = "11111111-1111-4111-8111-111111111111";
const char* const kUuidBen = "22222222-2222-4222-8222-222222222222";

bool hasText(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A small valid config: groups Stage and FOH, clients Anna and Ben.
const std::string kBaseText = R"(group "Stage" {}
group "FOH" {}

client "Anna" {
  id = "11111111-1111-4111-8111-111111111111"
  # first key
  key "Stage" {
    autoJoin = true
  }
  # direct line
  key "Ben" {}
}

client "Ben" {
  id = "22222222-2222-4222-8222-222222222222"
}
)";

ServerSettings parseOk(const std::string& text) {
    ServerLoadResult result = ServerConfigFile::parse(text, "server.hcl");
    if (!result.isOk()) {
        std::cerr << *result.error << "\n";
    }
    CHECK(result.isOk());
    return std::move(*result.settings);
}

// The parse or validation error of the text, empty if it is valid.
std::string getError(const std::string& text) {
    ServerLoadResult result = ServerConfigFile::parse(text, "server.hcl");
    if (!result.isOk()) {
        return *result.error;
    }
    return validate(*result.settings).value_or("");
}

void checkError(const std::string& text, const std::string& expectedError) {
    const std::string error = getError(text);
    if (error != expectedError) {
        std::cerr << "expected: " << expectedError << "\n     got: " << error << "\n";
    }
    CHECK(error == expectedError);
}

// A fresh path in the temp directory, removed with the object.
struct TempFile {
    fs::path path;
    TempFile() {
        static int counter = 0;
        path = fs::temp_directory_path() /
               ("interkom_server_v2_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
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
    std::ostringstream text;
    text << input.rdbuf();
    return text.str();
}

void exampleFileLoadsAndValidates() {
    const std::string path = std::string(INTERKOM_SOURCE_DIR) + "/config/server.hcl";
    ServerLoadResult result = ServerConfigFile::loadFile(path);
    if (!result.isOk()) {
        std::cerr << *result.error << "\n";
    }
    CHECK(result.isOk());
    const ServerSettings& settings = *result.settings;
    const auto error = validate(settings);
    if (error) {
        std::cerr << *error << "\n";
    }
    CHECK(!error);
    CHECK(settings.configDir == std::string(INTERKOM_SOURCE_DIR) + "/config");
    CHECK(settings.server.controlPort == 7700);
    CHECK(settings.server.dimDb == -12);
    CHECK(settings.groups.size() == 3 && settings.groups[0].name == "Stage" && settings.groups[2].name == "Cam");
    const ClientEntry* anna = settings.findClient("Anna");
    CHECK(anna != nullptr && anna->id == "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10");
    CHECK(anna->link == std::optional<std::string>("wifi"));
    CHECK(anna->keys.size() == 3 && anna->keys[0].target == "Stage" && anna->keys[2].target == "Ben");
    CHECK(anna->keys[0].autoJoin && !anna->keys[0].autoTalk);
    const ClientEntry* cleo = settings.findClient("Cleo");
    CHECK(cleo != nullptr && cleo->keys.size() == 2 && !cleo->keys[1].autoJoin && !cleo->keys[1].autoTalk);
    CHECK(settings.findTargetKind("FOH") == TargetKind::Group);
    CHECK(settings.findTargetKind("Ben") == TargetKind::Client);
    CHECK(!settings.findTargetKind("ben").has_value());
    CHECK(hasText(describeServerSettings(settings), "client Anna"));
}

void defaultsAndIds() {
    const ServerSettings settings = parseOk("client \"Anna\" {\n  id = \"11111111-1111-4111-8111-11111111111A\"\n}\n");
    CHECK(!validate(settings));
    CHECK(settings.server.controlPort == 7700);
    CHECK(settings.server.dimDb == -12);
    CHECK(settings.clients[0].id == "11111111-1111-4111-8111-11111111111a");
    CHECK(settings.findClientById("11111111-1111-4111-8111-11111111111A") == &settings.clients[0]);
    CHECK(parseOk("server {\n  dimDb = -6.5\n}\n").server.dimDb == -6.5);
}

void validationErrorsCarryLines() {
    const std::string anna = "client \"Anna\" {\n  id = \"11111111-1111-4111-8111-111111111111\"\n";
    checkError("group \"Anna\" {}\n" + anna + "}\n", "server.hcl:2: name \"Anna\" is used twice");
    checkError("group \"Stage\" {}\ngroup \"Stage\" {}\n", "server.hcl:2: name \"Stage\" is used twice");
    checkError("group \"A,B\" {}\n", "server.hcl:1: invalid name \"A,B\": 1 to 64 characters, no comma or control characters");
    checkError("group \"\" {}\n", "server.hcl:1: invalid name \"\": 1 to 64 characters, no comma or control characters");
    checkError("group \"A\\tB\" {}\n",
               "server.hcl:1: invalid name \"A\tB\": 1 to 64 characters, no comma or control characters");
    checkError("group \"" + std::string(65, 'x') + "\" {}\n",
               "server.hcl:1: invalid name \"" + std::string(65, 'x') + "\": 1 to 64 characters, no comma or control characters");
    std::string longUtf8Name;
    for (int index = 0; index < 64; ++index) longUtf8Name += "\xC3\xA9";
    checkError("group \"" + longUtf8Name + "\" {}\n", "");
    checkError("group \"Stage\" {\n  name = \"x\"\n}\n", "server.hcl:2: unknown attribute 'name' in group \"Stage\"");
    checkError("group {}\n", "server.hcl:1: block 'group' needs exactly one label");
    checkError("client \"Anna\" {\n}\n", "server.hcl:1: client \"Anna\" needs an id");
    checkError("client \"Anna\" {\n  id = \"nope\"\n}\n", "server.hcl:2: id \"nope\" of client \"Anna\" is not a UUID");
    checkError(anna + "}\nclient \"Ben\" {\n  id = \"11111111-1111-4111-8111-111111111111\"\n}\n",
               "server.hcl:5: id \"11111111-1111-4111-8111-111111111111\" of client \"Ben\" is used twice");
    checkError(anna + "  link = \"lte\"\n}\n", "server.hcl:3: link of client \"Anna\" must be ethernet or wifi");
    checkError(anna + "  key \"Stage\" {}\n}\n", "server.hcl:3: key \"Stage\" of client \"Anna\" is no group or client");
    checkError(anna + "  key \"Anna\" {}\n}\n", "server.hcl:3: client \"Anna\" cannot have a key of itself");
    checkError("group \"Stage\" {}\n" + anna + "  key \"Stage\" {}\n  key \"Stage\" {}\n}\n",
               "server.hcl:5: duplicate key \"Stage\" in client \"Anna\"");
    checkError("group \"Stage\" {}\n" + anna + "  key \"Stage\" {\n    hear = true\n  }\n}\n",
               "server.hcl:5: unknown attribute 'hear' in client \"Anna\" key \"Stage\"");
    checkError("group \"Stage\" {}\n" + anna + "  key \"Stage\" {\n    autoJoin = 1\n  }\n}\n",
               "server.hcl:5: attribute 'autoJoin' must be true or false");
    checkError(anna + "  group \"x\" {}\n}\n", "server.hcl:3: unknown block 'group' in client \"Anna\"");
    checkError("server {\n  dimDb = -61\n}\n", "server.hcl:2: dimDb must be -60..0");
    checkError("server {\n  dimDb = 0.5\n}\n", "server.hcl:2: dimDb must be -60..0");
    checkError("server {\n  dimDb = \"loud\"\n}\n", "server.hcl:2: attribute 'dimDb' must be a number");
    checkError("server {\n  controlPort = 0\n}\n", "server.hcl:2: controlPort must be 1..65535");
    CHECK(hasText(getError(anna + "  jitter {\n    startLevel = 9\n  }\n}\n"), "server.hcl:3: client \"Anna\" with jitter"));
    checkError("grp {}\n", "server.hcl:1: unknown block 'grp'");
}

// A config with the given number of groups named `Group <n> <padding>` and two clients.
std::string makeBigConfig(int groupCount, const std::string& padding) {
    std::string text;
    for (int index = 0; index < groupCount; ++index) {
        text += "group \"Group " + std::to_string(index) + " " + padding + "\" {}\n";
    }
    return text + "client \"Anna\" {\n  id = \"" + kUuidAnna + "\"\n}\nclient \"Ben\" {\n  id = \"" + kUuidBen + "\"\n}\n";
}

void worstCaseFrameSize() {
    const ServerSettings smallSettings = parseOk(kBaseText);
    const std::size_t smallBytes = getWorstKeyStateFrameBytes(smallSettings, *smallSettings.findClient("Anna"));
    CHECK(smallBytes > 1000 && smallBytes < kMaxFrameBytes);
    // 1290 bytes plus the empty `~error:` arg of an error response.
    CHECK(smallBytes == 1290 + 7);
    std::string escapedText = kBaseText;
    escapedText.replace(escapedText.find("\"FOH\""), 5, "\"F:H\"");
    const ServerSettings escapedSettings = parseOk(escapedText);
    // F:H appears in the key record and in `groups`, each escaped to two bytes more than FOH.
    CHECK(getWorstKeyStateFrameBytes(escapedSettings, *escapedSettings.findClient("Anna")) == smallBytes + 2);
    const std::size_t talkersBytes = getWorstTalkersFrameBytes(smallSettings, *smallSettings.findClient("Anna"));
    // One record: name Ben, via:group with the longest group name Stage.
    const std::string expectedTalkers = "RAPTOR:2:4294967295|TALKERS-2-6-4~talkers:4294967295"
                                        "~talkers.1.name:Ben~talkers.1.via:group~talkers.1.group:Stage\n";
    CHECK(talkersBytes == expectedTalkers.size());

    const std::string padding(40, 'p');
    int groupCount = 1;
    while (getError(makeBigConfig(groupCount, padding)).empty()) {
        ++groupCount;
    }
    const std::string error = getError(makeBigConfig(groupCount, padding));
    CHECK(hasText(error, "server.hcl:" + std::to_string(groupCount + 1) + ": client \"Anna\": worst-case key state frame is "));
    CHECK(hasText(error, "bytes, over 8192"));
    const ServerSettings lastValid = parseOk(makeBigConfig(groupCount - 1, padding));
    CHECK(getWorstKeyStateFrameBytes(lastValid, lastValid.clients[0]) <= kMaxFrameBytes);
    const ServerSettings firstInvalid = parseOk(makeBigConfig(groupCount, padding));
    CHECK(getWorstKeyStateFrameBytes(firstInvalid, firstInvalid.clients[0]) > kMaxFrameBytes);
}

void talkersFrameSizeCanFail() {
    std::string text = "group \"" + std::string(64, 'g') + "\" {}\n";
    for (int index = 0; index < 60; ++index) {
        std::ostringstream uuid;
        uuid << "11111111-1111-4111-8111-" << std::setfill('0') << std::setw(12) << index;
        text += "client \"" + std::to_string(index) + std::string(60, 'c') + "\" {\n  id = \"" + uuid.str() + "\"\n}\n";
    }
    const ServerSettings settings = parseOk(text);
    CHECK(getWorstTalkersFrameBytes(settings, settings.clients[0]) > kMaxFrameBytes);
    CHECK(hasText(getError(text), "worst-case"));
}

void resolveKnownAndUnknownClients() {
    ServerSettings settings = parseOk(std::string(R"(jitter "wifi" {
  storeChunks = 512
}
)") + kBaseText + "client \"Cleo\" {\n  id = \"33333333-3333-4333-8333-333333333333\"\n  link = \"wifi\"\n  jitter {\n    startLevel = 2\n  }\n}\n");
    const EffectiveClientConfig anna = resolveClientConfig(settings, std::string(kUuidAnna), "wifi");
    CHECK(anna.isKnown && anna.name == "Anna");
    CHECK(anna.jitter.storeChunks == 512);
    CHECK((anna.groups == std::vector<std::string>{"Stage", "FOH"}));
    CHECK((anna.clients == std::vector<std::string>{"Ben", "Cleo"}));
    CHECK(anna.pingIntervalMs == settings.server.pingIntervalMs);
    const EffectiveClientConfig cleo = resolveClientConfig(settings, "33333333-3333-4333-8333-333333333333", "ethernet");
    CHECK(cleo.jitter.storeChunks == 512 && cleo.jitter.startLevel == 2);
    const EffectiveClientConfig stranger = resolveClientConfig(settings, "99999999-9999-4999-8999-999999999999", "wifi");
    CHECK(!stranger.isKnown && stranger.name.empty() && stranger.groups.empty() && stranger.clients.empty());
    CHECK(stranger.jitter.storeChunks == 512);
    CHECK(resolveClientConfig(settings, "99999999-9999-4999-8999-999999999999", "lte").jitter.storeChunks ==
          JitterConfig{}.storeChunks);
}

void resolveClientDspOverrides() {
    const ServerSettings settings = parseOk(R"(dsp {
  input {
    highpass {
      enabled = true
      frequencyHz = 80
    }
  }
}
client "Anna" {
  id = "11111111-1111-4111-8111-111111111111"
  dsp {
    input {
      highpass {
        frequencyHz = 120
      }
    }
  }
}
)");
    CHECK(resolveClientDsp(settings, kUuidAnna).highpass.frequencyHz == 120);
    CHECK(resolveClientConfig(settings, kUuidAnna, "ethernet").dsp.highpass.frequencyHz == 120);
    CHECK(resolveClientDsp(settings, kUuidBen).highpass.frequencyHz == 80);
}

void addKeyKeepsComments() {
    TempFile file;
    writeText(file.path, kBaseText);
    KeyEditResult added = addConfigKey(file.str(), "Anna", "FOH", 2);
    CHECK(added.isOk() && added.error.empty());
    const ClientEntry* anna = added.settings->findClient("Anna");
    CHECK(anna->keys.size() == 3 && anna->keys[1].target == "FOH" && anna->keys[1].autoJoin && !anna->keys[1].autoTalk);
    std::string expectedText = kBaseText;
    expectedText.insert(expectedText.find("  # direct line"), "  key \"FOH\" {\n  }\n");
    CHECK(readText(file.path) == expectedText);

    CHECK(removeConfigKey(file.str(), "Anna", "FOH").isOk());
    CHECK(readText(file.path) == kBaseText);
    KeyEditResult first = addConfigKey(file.str(), "Anna", "FOH", 1);
    CHECK(first.isOk() && first.settings->findClient("Anna")->keys[0].target == "FOH");
    CHECK(removeConfigKey(file.str(), "Anna", "FOH").isOk());
    KeyEditResult last = addConfigKey(file.str(), "Ben", "Anna", std::nullopt);
    CHECK(last.isOk() && last.settings->findClient("Ben")->keys.size() == 1);
    CHECK(hasText(readText(file.path), "  id = \"22222222-2222-4222-8222-222222222222\"\n  key \"Anna\" {\n  }\n}\n"));
    KeyEditResult end = addConfigKey(file.str(), "Anna", "FOH", 3);
    CHECK(end.isOk() && end.settings->findClient("Anna")->keys[2].target == "FOH");
}

void removeKeyKeepsComments() {
    TempFile file;
    writeText(file.path, kBaseText);
    KeyEditResult removed = removeConfigKey(file.str(), "Anna", "Ben");
    CHECK(removed.isOk() && removed.settings->findClient("Anna")->keys.size() == 1);
    std::string expectedText = kBaseText;
    expectedText.erase(expectedText.find("  key \"Ben\" {}\n"), std::string("  key \"Ben\" {}\n").size());
    CHECK(readText(file.path) == expectedText);
}

void keyEditErrorsLeaveFileUnchanged() {
    TempFile file;
    writeText(file.path, kBaseText);
    using Status = KeyEditResult::Status;
    CHECK(addConfigKey(file.str(), "Anna", "Cam", std::nullopt).status == Status::NotFound);
    CHECK(addConfigKey(file.str(), "Nobody", "FOH", std::nullopt).status == Status::NotFound);
    CHECK(addConfigKey(file.str(), "Anna", "Stage", std::nullopt).status == Status::Conflict);
    CHECK(addConfigKey(file.str(), "Anna", "Anna", std::nullopt).status == Status::InvalidArgument);
    CHECK(addConfigKey(file.str(), "Anna", "FOH", 0).status == Status::InvalidArgument);
    CHECK(addConfigKey(file.str(), "Anna", "FOH", 4).status == Status::InvalidArgument);
    CHECK(removeConfigKey(file.str(), "Anna", "FOH").status == Status::NotFound);
    CHECK(removeConfigKey(file.str(), "Nobody", "FOH").status == Status::NotFound);
    CHECK(readText(file.path) == kBaseText);

    const DocumentSaveFunction failingSave = [](const hcl::HclDocument&, const std::string&) {
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "disk full", 0, false});
    };
    KeyEditResult failed = addConfigKey(file.str(), "Anna", "FOH", std::nullopt, failingSave);
    CHECK(failed.status == Status::WriteFailed && hasText(failed.error, "disk full") && !failed.settings);
    CHECK(removeConfigKey(file.str(), "Anna", "Ben", failingSave).status == Status::WriteFailed);
    CHECK(readText(file.path) == kBaseText);

    const DocumentSaveFunction replacedSave = [](const hcl::HclDocument& document, const std::string& path) {
        CHECK(!document.saveFile(path));
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "directory sync failed", 0, true});
    };
    KeyEditResult replaced = addConfigKey(file.str(), "Anna", "FOH", std::nullopt, replacedSave);
    CHECK(replaced.isOk() && replaced.settings && hasText(replaced.error, "directory sync failed"));

    std::string invalidText = kBaseText + "server {\n  dimDb = 5\n}\n";
    writeText(file.path, invalidText);
    KeyEditResult invalid = removeConfigKey(file.str(), "Anna", "Ben");
    CHECK(invalid.status == Status::InvalidConfig && hasText(invalid.error, "dimDb"));
    CHECK(readText(file.path) == invalidText);
    TempFile missingFile;
    CHECK(addConfigKey(missingFile.str(), "Anna", "FOH", std::nullopt).status == Status::InvalidConfig);
}

void keyEditRetriesWhenFileChanged() {
    using Status = KeyEditResult::Status;
    TempFile file;
    writeText(file.path, kBaseText);
    int loadCount = 0;
    const std::function<void()> changeOnce = [&]() {
        if (++loadCount == 1) writeText(file.path, kBaseText + "# edited elsewhere\n");
    };
    KeyEditResult retried = addConfigKey(file.str(), "Anna", "FOH", std::nullopt, {}, changeOnce);
    CHECK(retried.isOk() && loadCount == 2);
    CHECK(hasText(readText(file.path), "# edited elsewhere\n") && hasText(readText(file.path), "key \"FOH\""));

    writeText(file.path, kBaseText);
    loadCount = 0;
    const std::function<void()> changeAlways = [&]() {
        writeText(file.path, kBaseText + "# edit " + std::to_string(++loadCount) + "\n");
    };
    KeyEditResult failed = removeConfigKey(file.str(), "Anna", "Ben", {}, changeAlways);
    CHECK(failed.status == Status::InvalidConfig && hasText(failed.error, "changed") && !failed.settings);
    CHECK(loadCount == 2 && readText(file.path) == kBaseText + "# edit 2\n");
}

} // namespace

int main() {
    exampleFileLoadsAndValidates();
    defaultsAndIds();
    validationErrorsCarryLines();
    worstCaseFrameSize();
    talkersFrameSizeCanFail();
    resolveKnownAndUnknownClients();
    resolveClientDspOverrides();
    addKeyKeepsComments();
    removeKeyKeepsComments();
    keyEditErrorsLeaveFileUnchanged();
    keyEditRetriesWhenFileChanged();
    std::printf("server config v2 tests passed\n");
    return 0;
}
