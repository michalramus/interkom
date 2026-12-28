#include "config/ConfigWatcher.hpp"

#include <filesystem>
#include <utility>

namespace {

std::optional<FileStamp> readFileStamp(const std::string& path) {
    std::error_code error;
    const auto modifiedTime = std::filesystem::last_write_time(path, error);
    if (error) return std::nullopt;
    const auto sizeBytes = std::filesystem::file_size(path, error);
    if (error) return std::nullopt;
    return FileStamp{static_cast<std::int64_t>(modifiedTime.time_since_epoch().count()), sizeBytes};
}

} // namespace

ConfigWatcher::ConfigWatcher(std::string path, std::chrono::milliseconds pollInterval, StatFunction getStamp,
                             ClockFunction getNow)
    : path_(std::move(path)), pollInterval_(pollInterval), getStamp_(std::move(getStamp)), getNow_(std::move(getNow)) {
    if (!getStamp_) getStamp_ = readFileStamp;
    if (!getNow_) getNow_ = [] { return std::chrono::steady_clock::now(); };
    reportedStamp_ = getStamp_(path_);
    nextPollTime_ = getNow_() + pollInterval_;
}

bool ConfigWatcher::hasChanged() {
    const auto now = getNow_();
    if (now < nextPollTime_) return false;
    nextPollTime_ = now + pollInterval_;
    const std::optional<FileStamp> latestStamp = getStamp_(path_);
    // A missing file is a save in progress; wait for it to come back.
    if (!latestStamp) return false;
    if (latestStamp == reportedStamp_) {
        pendingStamp_.reset();
        return false;
    }
    if (pendingStamp_ != latestStamp) {
        pendingStamp_ = latestStamp;
        return false;
    }
    reportedStamp_ = latestStamp;
    pendingStamp_.reset();
    return true;
}
