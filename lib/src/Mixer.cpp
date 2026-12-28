#include "Mixer.hpp"

#include "Converters.hpp"
#include "Input.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>
#include <vector>

namespace {

// The entry holding input, or nullptr.
template <typename Entry>
Entry* findInput(std::span<Entry> entries, const Input* input) {
    const auto found = std::find_if(entries.begin(), entries.end(), [input](const Entry& e) { return e.input == input; });
    return found == entries.end() ? nullptr : &*found;
}

} // namespace

Mixer::Mixer(std::uint32_t framesPerChunk)
    : Input(framesPerChunk), acc_(frames()), sum_(frames()) {
    for (Layout& layout : layouts_) {
        layout.entries.reserve(kMaxInputs); // the only allocation a layout ever makes
    }
    // Version 1: empty, and counted as seen, so the other two are free.
    layouts_[0].version = 1;
    current_.store(layouts_.data(), std::memory_order_release);
    seen_.store(1, std::memory_order_release);
}

const Mixer::Layout& Mixer::getLatestPublishedLayout() const {
    // Only this (control) thread stores current_, so it needs no ordering to read it.
    return *current_.load(std::memory_order_relaxed);
}

bool Mixer::isInputValid(const Input* input) const {
    return input != nullptr && input != this && input->frames() == frames();
}

Mixer::Layout* Mixer::findFreeLayout() {
    // Older than what produce() last acknowledged: it reads only newer ones now.
    // Never the latest, whose version is >= seen_. Unused layouts are version 0.
    const std::uint64_t seen = seenVersion();
    const auto free = std::find_if(layouts_.begin(), layouts_.end(),
                                   [seen](const Layout& layout) { return layout.version < seen; });
    return free == layouts_.end() ? nullptr : &*free;
}

void Mixer::makeCurrent(Layout& layout) {
    layout.version = getLatestPublishedLayout().version + 1;
    current_.store(&layout, std::memory_order_release);
}

bool Mixer::publish(std::span<const Entry> layout) {
    if (layout.size() > kMaxInputs) {
        return false;
    }
    for (auto entry = layout.begin(); entry != layout.end(); ++entry) {
        if (!isInputValid(entry->input) || entry->weight == 0 ||
            findInput(std::span{layout.begin(), entry}, entry->input) != nullptr) { // a duplicate
            return false;
        }
    }
    Layout* next = findFreeLayout();
    if (next == nullptr) {
        return false;
    }
    next->entries.assign(layout.begin(), layout.end()); // within capacity
    makeCurrent(*next);
    return true;
}

bool Mixer::setWeight(Input* input, std::uint8_t weight) {
    const Layout& latestLayout = getLatestPublishedLayout();
    const Entry* const latestEntry = findInput(std::span{latestLayout.entries}, input);
    if (latestEntry != nullptr && latestEntry->weight == weight) {
        return true; // nothing to change: publish nothing, take no slot
    }
    if (!isInputValid(input) ||
        (latestEntry == nullptr && (weight == 0 || latestLayout.entries.size() == kMaxInputs))) {
        return false;
    }
    Layout* nextLayout = findFreeLayout();
    if (nextLayout == nullptr) {
        return false;
    }
    // Its position, the same in the copy; 0 and unused when the input is new.
    const std::uint32_t entryIndex =
        latestEntry == nullptr ? 0 : static_cast<std::uint32_t>(latestEntry - latestLayout.entries.data());
    std::vector<Entry>& nextEntries = nextLayout->entries;
    nextEntries.assign(latestLayout.entries.begin(), latestLayout.entries.end()); // within capacity
    if (latestEntry == nullptr) {
        nextEntries.push_back({input, weight}); // < kMaxInputs entries: within capacity
    } else if (weight == 0) { //remove entry
        nextEntries[entryIndex] = nextEntries.back(); // order does not matter in a sum
        nextEntries.pop_back();
    } else {
        nextEntries[entryIndex].weight = weight;
    }
    makeCurrent(*nextLayout);
    return true;
}

std::uint8_t Mixer::weight(const Input* input) const {
    const Entry* found = findInput(std::span{getLatestPublishedLayout().entries}, input);
    return found == nullptr ? std::uint8_t{0} : found->weight;
}

bool Mixer::canPublish() const {
    const std::uint64_t seen = seenVersion();
    return std::any_of(layouts_.begin(), layouts_.end(), [seen](const Layout& layout) { return layout.version < seen; });
}

bool Mixer::synced() const {
    return seenVersion() == version();
}

std::uint64_t Mixer::version() const {
    return getLatestPublishedLayout().version;
}

std::uint64_t Mixer::seenVersion() const {
    return seen_.load(std::memory_order_acquire);
}

const std::int32_t* Mixer::produce() {
    const Layout* layout = current_.load(std::memory_order_acquire);

    // Input by input, each summed straight from its own chunk into int64 (nothing
    // is copied in); saturated once per frame, after the whole sum.
    std::fill(acc_.begin(), acc_.end(), std::int64_t{0});
    const std::uint32_t frames = this->frames(); // == acc_.size() == sum_.size()
    for (const Entry& entry : layout->entries) {
        const std::int32_t* chunk = entry.input->pull(tick());
        const std::int64_t weight = entry.weight;
        for (std::uint32_t f = 0; f < frames; ++f) {
            acc_[f] += weight * chunk[f];
        }
    }
    // Back to unity gain, rounded to nearest.
    constexpr std::int64_t kRoundingOffset = Mixer::kUnityWeight / 2;
    for (std::uint32_t f = 0; f < frames; ++f) {
        sum_[f] = toInt32((acc_[f] + kRoundingOffset) >> kUnityShift);
    }
    // After the last read of the layout and its inputs: control may now reuse
    // older layouts and destroy inputs they alone held.
    seen_.store(layout->version, std::memory_order_release);
    return sum_.data();
}
