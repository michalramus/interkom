#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

// What a poll sees of the config file.
struct FileStamp {
    std::int64_t modifiedTicks = 0;
    std::uint64_t sizeBytes = 0;
    std::uint64_t contentHash = 0; // FNV-1a 64 of the file bytes
    bool operator==(const FileStamp& other) const = default;
};

// Finds out by polling that a file changed and stayed unchanged for one more poll. Control thread only.
class ConfigWatcher {
public:
    using StatFunction = std::function<std::optional<FileStamp>(const std::string& path)>;
    using ClockFunction = std::function<std::chrono::steady_clock::time_point()>;

    // Empty functions get the real file system and clock; the file as it is now is not a change.
    ConfigWatcher(std::string path, std::chrono::milliseconds pollInterval = std::chrono::milliseconds(1000),
                  StatFunction getStamp = {}, ClockFunction getNow = {});

    // Call on every control tick; true once per change, after the file was stable for one poll.
    bool hasChanged();
    // Takes the file as it is now as already seen, so it is not reported.
    void syncToFile();

private:
    std::string path_;
    std::chrono::milliseconds pollInterval_;
    StatFunction getStamp_;
    ClockFunction getNow_;
    std::optional<FileStamp> reportedStamp_;
    std::optional<FileStamp> pendingStamp_;
    std::chrono::steady_clock::time_point nextPollTime_;
};
