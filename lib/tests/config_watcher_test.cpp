// ConfigWatcher: a changed file is reported once, after it stayed the same for one more poll.

#include "check.hpp"
#include "config/ConfigWatcher.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>

using namespace std::chrono_literals;

namespace {

// A file and a clock the test moves by hand.
struct Fixture {
    std::optional<FileStamp> stamp = FileStamp{100, 10};
    std::chrono::steady_clock::time_point now{std::chrono::seconds(1000)};
    ConfigWatcher watcher{"server.hcl", 1000ms, [this](const std::string&) { return stamp; }, [this] { return now; }};

    // Moves the clock by one poll interval and polls.
    bool pollAfterInterval() {
        now += 1000ms;
        return watcher.hasChanged();
    }
};

void testNoChangeNoTrigger() {
    Fixture fixture;
    for (int pollNumber = 0; pollNumber < 5; ++pollNumber) CHECK(!fixture.pollAfterInterval());
}

void testChangeTriggersAfterOneStablePoll() {
    Fixture fixture;
    fixture.stamp = FileStamp{200, 10};
    CHECK(!fixture.pollAfterInterval());
    CHECK(fixture.pollAfterInterval());
    CHECK(!fixture.pollAfterInterval());
}

void testChangingFileWaitsUntilStable() {
    Fixture fixture;
    fixture.stamp = FileStamp{200, 10};
    CHECK(!fixture.pollAfterInterval());
    fixture.stamp = FileStamp{300, 25};
    CHECK(!fixture.pollAfterInterval());
    CHECK(fixture.pollAfterInterval());
}

void testSizeChangeAloneTriggers() {
    Fixture fixture;
    fixture.stamp = FileStamp{100, 11};
    CHECK(!fixture.pollAfterInterval());
    CHECK(fixture.pollAfterInterval());
}

void testPollsOnlyEveryInterval() {
    Fixture fixture;
    fixture.stamp = FileStamp{200, 10};
    fixture.now += 500ms;
    CHECK(!fixture.watcher.hasChanged());
    fixture.now += 500ms;
    CHECK(!fixture.watcher.hasChanged()); // first sight of the change
    fixture.now += 300ms;
    CHECK(!fixture.watcher.hasChanged()); // too early for the stability poll
    fixture.now += 700ms;
    CHECK(fixture.watcher.hasChanged());
}

void testMissingFileIsWaitedOut() {
    Fixture fixture;
    fixture.stamp = std::nullopt;
    CHECK(!fixture.pollAfterInterval());
    fixture.stamp = FileStamp{100, 10}; // same file came back
    CHECK(!fixture.pollAfterInterval());
    CHECK(!fixture.pollAfterInterval());
}

void testChangeThenRevertDoesNotTrigger() {
    Fixture fixture;
    fixture.stamp = FileStamp{200, 10};
    CHECK(!fixture.pollAfterInterval());
    fixture.stamp = FileStamp{100, 10};
    CHECK(!fixture.pollAfterInterval());
    CHECK(!fixture.pollAfterInterval());
}

// Same size and modification time, different bytes: only the content tells.
void testSameStampDifferentContentTriggers() {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "interkom_config_watcher_test.hcl";
    const auto writeText = [&](const std::string& text) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    };
    writeText("aaaa");
    const auto modifiedTime = std::filesystem::last_write_time(path);
    std::chrono::steady_clock::time_point now{std::chrono::seconds(1000)};
    ConfigWatcher watcher{path.string(), 1000ms, {}, [&] { return now; }};
    writeText("bbbb");
    std::filesystem::last_write_time(path, modifiedTime);
    now += 1000ms;
    CHECK(!watcher.hasChanged());
    now += 1000ms;
    CHECK(watcher.hasChanged());
    std::filesystem::remove(path);
}

} // namespace

int main() {
    testSameStampDifferentContentTriggers();
    testNoChangeNoTrigger();
    testChangeTriggersAfterOneStablePoll();
    testChangingFileWaitsUntilStable();
    testSizeChangeAloneTriggers();
    testPollsOnlyEveryInterval();
    testMissingFileIsWaitedOut();
    testChangeThenRevertDoesNotTrigger();
    return 0;
}
