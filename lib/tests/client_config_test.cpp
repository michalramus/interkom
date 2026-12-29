// client.hcl loading, validation and write-back that keeps comments.

#include "check.hpp"
#include "config/ClientConfigFile.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {

const std::string kFullText = R"(# client config
client {
  id         = "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10"
  link       = "wifi"
  serverHost = "10.0.0.5"
  serverPort = 7100
  rtpPort    = 6000
  volume     = 80
  gain       = 120
}
device {
  sampleRate     = 44100
  framesPerChunk = 441
  playoutChunks  = 3
}
)";

ClientConfigFile loadOk(const std::string& text) {
    ClientConfigFile::LoadResult result = ClientConfigFile::parse(text, "client.hcl");
    if (!result.isOk()) {
        std::cerr << "load failed: " << *result.error << "\n";
    }
    CHECK(result.isOk());
    return std::move(*result.file);
}

std::string loadError(const std::string& text) {
    ClientConfigFile::LoadResult result = ClientConfigFile::parse(text, "client.hcl");
    CHECK(!result.isOk());
    return *result.error;
}

std::string validateText(const std::string& text) {
    return validate(loadOk(text).getSettings()).value_or("");
}

bool hasText(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string getTempPath(const std::string& name) {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "interkom_client_config_test";
    std::filesystem::create_directories(directory);
    return (directory / name).string();
}

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
}

std::string readFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

ClientConfigFile loadFileOk(const std::string& path) {
    ClientConfigFile::LoadResult result = ClientConfigFile::loadFile(path);
    CHECK(result.isOk());
    return std::move(*result.file);
}

void fullFileIsParsed() {
    const ClientSettings settings = loadOk(kFullText).getSettings();
    CHECK(settings.id == "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10" && settings.link == "wifi");
    CHECK(settings.serverHost == "10.0.0.5" && settings.serverPort == 7100 && settings.rtpPort == 6000);
    CHECK(settings.volume == 80 && settings.gain == 120);
    CHECK(settings.device.sampleRate == 44100 && settings.device.framesPerChunk == 441);
    CHECK(settings.device.playoutChunks == 3 && settings.device.captureChunks == DeviceConfig{}.captureChunks);
    CHECK(!validate(settings).has_value());
}

void missingBlocksKeepDefaults() {
    const ClientSettings settings = loadOk("").getSettings();
    CHECK(settings.id.empty() && settings.link == "ethernet" && settings.serverPort == 7000);
    CHECK(settings.rtpPort == 0 && settings.volume == 100 && settings.gain == 100);
    CHECK(settings.device.sampleRate == DeviceConfig{}.sampleRate);
    CHECK(!validate(settings).has_value());
}

void unknownNamesAndTypesAreRejected() {
    CHECK(loadError("client {\n  colour = 1\n}\n") == "client.hcl:2: unknown attribute 'colour' in client");
    CHECK(loadError("device {\n  nope = 1\n}\n") == "client.hcl:2: unknown attribute 'nope' in device");
    CHECK(loadError("speaker {}\n") == "client.hcl:1: unknown block 'speaker'");
    CHECK(loadError("client {\n  volume = \"loud\"\n}\n") ==
          "client.hcl:2: attribute 'volume' must be a non-negative integer");
    CHECK(loadError("client {\n  serverHost = 1\n}\n") == "client.hcl:2: attribute 'serverHost' must be a string");
    CHECK(loadError("client {}\nclient {}\n") == "client.hcl:2: duplicate block 'client'");
    CHECK(loadError("device \"x\" {}\n") == "client.hcl:1: block 'device' takes no label");
}

void duplicateAttributesAreRejected() {
    CHECK(loadError("client {\n  volume = 1\n  volume = 2\n}\n") == "client.hcl:3: duplicate attribute 'volume'");
    CHECK(loadError("device {\n  playoutChunks = 1\n  playoutChunks = 2\n}\n") ==
          "client.hcl:3: duplicate attribute 'playoutChunks'");
}

void validationErrorsHaveLines() {
    CHECK(validateText("client {\n  link = \"lte\"\n}\n") == "client.hcl:2: link must be ethernet or wifi");
    CHECK(validateText("client {\n  serverHost = \"\"\n}\n") == "client.hcl:2: serverHost must not be empty");
    CHECK(validateText("client {\n  serverPort = 0\n}\n") == "client.hcl:2: serverPort must be 1..65535");
    CHECK(validateText("client {\n  rtpPort = 65536\n}\n") == "client.hcl:2: rtpPort must be 0..65535");
    CHECK(validateText("client {\n  volume = 201\n}\n") == "client.hcl:2: volume must be 0..200");
    CHECK(validateText("client {\n  gain = 201\n}\n") == "client.hcl:2: gain must be 0..200");
    CHECK(validateText("client {\n  id = \"abc\"\n}\n") == "client.hcl:2: id \"abc\" is not a UUID");
    CHECK(hasText(validateText("device {\n  playoutChunks = 0\n}\n"), "playoutChunks must be > 0"));
    CHECK(hasText(validateText("device {\n  playoutChunks = 0\n}\n"), "client.hcl:1:"));
    CHECK(validateText("client {\n  rtpPort = 0\n  volume = 0\n  gain = 200\n}\n").empty());
}

void ensureClientIdWritesOnceAndKeepsComments() {
    const std::string path = getTempPath("ensure.hcl");
    writeFile(path, "# my client\nclient {\n  link = \"wifi\" # radio\n}\n# trailer\n");
    ClientConfigFile file = loadFileOk(path);
    CHECK(file.getSettings().id.empty());
    CHECK(!file.ensureClientId().has_value());
    const std::string generatedId = file.getSettings().id;
    CHECK(generatedId.size() == 36 && generatedId[14] == '4' && std::string("89ab").find(generatedId[19]) != std::string::npos);
    const std::string savedText = readFile(path);
    CHECK(hasText(savedText, "# my client") && hasText(savedText, "# radio") && hasText(savedText, "# trailer"));
    CHECK(hasText(savedText, "\"" + generatedId + "\""));
    CHECK(validate(loadFileOk(path).getSettings()) == std::nullopt);
    CHECK(loadFileOk(path).getSettings().id == generatedId);
    // A second call changes nothing.
    CHECK(!file.ensureClientId().has_value());
    CHECK(file.getSettings().id == generatedId && readFile(path) == savedText);
    CHECK(!loadFileOk(path).ensureClientId().has_value() && readFile(path) == savedText);
}

void ensureClientIdAddsMissingBlock() {
    const std::string path = getTempPath("ensure_empty.hcl");
    writeFile(path, "# only a comment\n");
    ClientConfigFile file = loadFileOk(path);
    CHECK(!file.ensureClientId().has_value());
    CHECK(hasText(readFile(path), "# only a comment"));
    CHECK(loadFileOk(path).getSettings().id == file.getSettings().id && !file.getSettings().id.empty());
}

void generatedIdsDiffer() {
    const std::string pathOne = getTempPath("ids_one.hcl");
    const std::string pathTwo = getTempPath("ids_two.hcl");
    writeFile(pathOne, "client {}\n");
    writeFile(pathTwo, "client {}\n");
    ClientConfigFile fileOne = loadFileOk(pathOne);
    ClientConfigFile fileTwo = loadFileOk(pathTwo);
    CHECK(!fileOne.ensureClientId().has_value() && !fileTwo.ensureClientId().has_value());
    CHECK(fileOne.getSettings().id != fileTwo.getSettings().id);
}

void saveVolumeAndGainKeepComments() {
    const std::string path = getTempPath("volume.hcl");
    writeFile(path, "client {\n  volume = 100 # loudness\n  # gain follows\n  gain = 100\n}\n");
    ClientConfigFile file = loadFileOk(path);
    CHECK(!file.saveVolume(70).has_value() && !file.saveGain(130).has_value());
    CHECK(file.getSettings().volume == 70 && file.getSettings().gain == 130);
    const std::string savedText = readFile(path);
    CHECK(hasText(savedText, "# loudness") && hasText(savedText, "# gain follows"));
    const ClientSettings reloaded = loadFileOk(path).getSettings();
    CHECK(reloaded.volume == 70 && reloaded.gain == 130);
}

void saveRejectsOutOfRangeValues() {
    const std::string path = getTempPath("range.hcl");
    writeFile(path, "client {\n  volume = 100\n}\n");
    ClientConfigFile file = loadFileOk(path);
    const std::string savedText = readFile(path);
    CHECK(file.saveVolume(201).has_value() && file.saveGain(201).has_value());
    CHECK(readFile(path) == savedText && file.getSettings().volume == 100 && file.getSettings().gain == 100);
    CHECK(!file.saveVolume(200).has_value() && !file.saveGain(0).has_value());
}

void concurrentSavesLeaveAValidFile() {
    const std::string path = getTempPath("concurrent.hcl");
    writeFile(path, "client {\n  volume = 100\n}\n");
    ClientConfigFile file = loadFileOk(path);
    std::thread volumeThread{[&] {
        for (int i = 0; i < 50; ++i) CHECK(!file.saveVolume(i % 2 == 0 ? 30 : 40));
    }};
    std::thread gainThread{[&] {
        for (int i = 0; i < 50; ++i) CHECK(!file.saveGain(i % 2 == 0 ? 50 : 60));
    }};
    volumeThread.join();
    gainThread.join();
    ClientConfigFile reloaded = loadFileOk(path);
    const std::uint32_t volume = reloaded.getSettings().volume;
    const std::uint32_t gain = reloaded.getSettings().gain;
    CHECK(volume == 30 || volume == 40);
    CHECK(gain == 50 || gain == 60);
}

void clientIdIsLowercased() {
    const ClientSettings settings =
        loadOk("client {\n  id = \"7B0C3A52-6F1E-4D2A-9C58-3E1D0A4B9F10\"\n}\n").getSettings();
    CHECK(settings.id == "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10");
}

void saveWithoutFileFails() {
    ClientConfigFile file = loadOk("client {}\n");
    CHECK(file.saveVolume(50).has_value());
}

void movedFromFileStaysSafe() {
    ClientConfigFile file = loadOk("client {}\n");
    ClientConfigFile movedTo = std::move(file);
    CHECK(file.saveVolume(50).has_value()); // NOLINT: moved-from use is the test
    CHECK(movedTo.saveVolume(50).has_value());
}

void fixedRtpPortNeedsAPort() {
    CHECK(!loadOk("").getSettings().fixedRtpPort);
    CHECK(loadOk("client {\n  rtpPort = 6000\n  fixedRtpPort = true\n}\n").getSettings().fixedRtpPort);
    CHECK(validateText("client {\n  rtpPort = 6000\n  fixedRtpPort = true\n}\n").empty());
    CHECK(validateText("client {\n  fixedRtpPort = true\n}\n") ==
          "client.hcl:2: fixedRtpPort needs rtpPort 1..65535");
}

void exampleFileLoadsAndValidates() {
    const std::string path = std::string(INTERKOM_SOURCE_DIR) + "/config/client.hcl";
    ClientConfigFile::LoadResult result = ClientConfigFile::loadFile(path);
    if (!result.isOk()) {
        std::cerr << *result.error << "\n";
    }
    CHECK(result.isOk());
    CHECK(!validate(result.file->getSettings()).has_value());
}

void defaultFileIsCreatedWhenMissing() {
    const std::filesystem::path directory = std::filesystem::path{getTempPath("default")} / "nested";
    std::filesystem::remove_all(directory);
    const std::string path = (directory / "client.hcl").string();
    CHECK(ClientConfigFile::createDefaultFile(path) == std::nullopt);
    const ClientConfigFile file = loadFileOk(path);
    CHECK(validate(file.getSettings()) == std::nullopt);
    CHECK(file.getSettings().serverHost == "intercom.local" && file.getSettings().volume == 100);
}

void defaultFileKeepsAnExistingFile() {
    const std::string path = getTempPath("default_existing.hcl");
    writeFile(path, kFullText);
    CHECK(ClientConfigFile::createDefaultFile(path) == std::nullopt);
    CHECK(readFile(path) == kFullText);
}

} // namespace

int main() {
    fullFileIsParsed();
    missingBlocksKeepDefaults();
    unknownNamesAndTypesAreRejected();
    duplicateAttributesAreRejected();
    validationErrorsHaveLines();
    ensureClientIdWritesOnceAndKeepsComments();
    ensureClientIdAddsMissingBlock();
    generatedIdsDiffer();
    saveVolumeAndGainKeepComments();
    saveRejectsOutOfRangeValues();
    clientIdIsLowercased();
    concurrentSavesLeaveAValidFile();
    saveWithoutFileFails();
    movedFromFileStaysSafe();
    fixedRtpPortNeedsAPort();
    exampleFileLoadsAndValidates();
    defaultFileIsCreatedWhenMissing();
    defaultFileKeepsAnExistingFile();
    std::cout << "client_config_test ok\n";
}
