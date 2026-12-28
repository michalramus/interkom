// Input's per-tick cache, the mixer and mix-minus, L16 conversion, and cli.hpp.

#include "check.hpp"
#include "cli.hpp"
#include "Converters.hpp"
#include "Input.hpp"
#include "Mixer.hpp"
#include "Subtractor.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <new>
#include <optional>
#include <utility>
#include <vector>

// Every heap allocation and free in this test binary is counted, so a test can
// check that a stretch of code does neither.
std::uint64_t g_allocations = 0;
std::uint64_t g_frees = 0;

void* operator new(std::size_t size) {
    ++g_allocations;
    if (void* memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc{};
}

void operator delete(void* memory) noexcept {
    ++g_frees;
    std::free(memory);
}

void operator delete(void* memory, std::size_t /*size*/) noexcept {
    ++g_frees;
    std::free(memory);
}

namespace {

using Samples = std::vector<std::int32_t>;

// Fills chunk n (from 0) with (n + 1) * step and counts how often it produced.
class Counter final : public Input {
  public:
    explicit Counter(std::uint16_t frames, std::int32_t step = 1)
        : Input(frames), step_(step), out_(frames) {}

    int produced = 0;

  protected:
    const std::int32_t* produce() override {
        ++produced;
        std::fill(out_.begin(), out_.end(), produced * step_);
        return out_.data();
    }

  private:
    std::int32_t step_;
    Samples out_;
};

// Constant chunk; runs onProduce (if set) inside produce(), i.e. mid-tick.
class Spy final : public Input {
  public:
    explicit Spy(std::uint16_t frames, std::int32_t value = 5) : Input(frames), out_(frames, value) {}

    std::function<void()> onProduce;

  protected:
    const std::int32_t* produce() override {
        if (onProduce) {
            onProduce();
        }
        return out_.data();
    }

  private:
    Samples out_;
};

Samples pull(Input& input, std::uint64_t tick) {
    const auto* chunk = input.pull(tick);
    return {chunk, chunk + input.frames()};
}

bool silent(const Samples& samples) {
    return std::all_of(samples.begin(), samples.end(), [](std::int32_t s) { return s == 0; });
}

void cachedPerTick() {
    Counter input{4};
    CHECK(pull(input, 0)[0] == 1);
    CHECK(pull(input, 0)[0] == 1); // same tick: cached, not produced again
    CHECK(pull(input, 1)[0] == 2);
    CHECK(input.produced == 2);
    CHECK(input.pull(2) == input.pull(2)); // the same memory, not a copy
}

// Control-thread shorthand: publish a braced layout.
bool publish(Mixer& mixer, std::initializer_list<Mixer::Entry> layout) {
    return mixer.publish({layout.begin(), layout.size()});
}

void mixes() {
    Counter a{4};
    Counter b{4, 10};
    Mixer mixer{4};
    std::uint64_t tick = 0;
    CHECK(silent(pull(mixer, tick++))); // no inputs yet

    CHECK(publish(mixer, {{&a, 1}, {&b, 1}}));
    CHECK(pull(mixer, tick++)[0] == 1 + 10);
    CHECK(pull(mixer, tick++)[0] == 2 + 20);

    CHECK(publish(mixer, {{&a, 1}}));
    CHECK(pull(mixer, tick++)[0] == 3);
    CHECK(b.produced == 2); // no longer pulled
}

// Sums go past int16 unclipped; weight 2 doubles that input.
void sumsUnclipped() {
    Counter loud{4, 30000};
    Counter louder{4, 30000};
    Counter quiet{4, -30000};
    Counter quieter{4, -30000};
    Mixer up{4};
    Mixer down{4};
    CHECK(publish(up, {{&loud, 2}, {&louder, 1}}));
    CHECK(publish(down, {{&quiet, 1}, {&quieter, 1}}));
    CHECK(pull(up, 0)[0] == 2 * 30000 + 30000);
    CHECK(pull(down, 0)[0] == -60000);
    CHECK(loud.produced == 1);

    // Clipping is toL16's job, on the way out.
    CHECK(toL16(pull(up, 0)[0]) == 32767);
    CHECK(toL16(pull(down, 0)[0]) == -32768);
    CHECK(loud.produced == 1);
}

void mixerSumIsUnclipped() {
    Counter a{4, 32000};
    Counter b{4, 2000};
    Mixer all{4};
    CHECK(publish(all, {{&a, 1}, {&b, 1}}));
    CHECK(pull(all, 0)[0] == 34000);
    CHECK(a.produced == 1);
}

void weightTwoDoublesInput() {
    Counter a{4, 3};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&a, 2}}));
    CHECK(pull(mixer, 0)[0] == 2 * 3);
    CHECK(a.produced == 1);

    Counter big{4, 30000};
    Mixer loud{4};
    CHECK(publish(loud, {{&big, 2}}));
    CHECK(pull(loud, 0)[0] == 60000); // unclipped
    CHECK(toL16(pull(loud, 0)[0]) == 32767);
}

// setWeight edits one entry of the published layout; 0 takes the input out.
void setWeightEditsLayout() {
    Counter a{4, 1};
    Mixer mixer{4};
    CHECK(mixer.setWeight(&a, 2));
    CHECK(pull(mixer, 0)[0] == 2);
    CHECK(mixer.setWeight(&a, 1));
    CHECK(pull(mixer, 1)[0] == 2); // weight 1 * chunk 2
    CHECK(mixer.setWeight(&a, 0));
    CHECK(silent(pull(mixer, 2)));
    CHECK(a.produced == 2); // gone: not pulled at tick 2
}

void removeUnknownFails() {
    Counter a{4};
    Counter b{4};
    Mixer mixer{4};
    CHECK(!mixer.setWeight(&a, 0)); // never added
    CHECK(mixer.weight(&a) == 0);
    CHECK(mixer.setWeight(&b, 1));
    pull(mixer, 0);
    CHECK(!mixer.setWeight(&a, 0));
    CHECK(mixer.weight(&b) == 1 && mixer.weight(&a) == 0);
    CHECK(mixer.setWeight(&b, 0));
    pull(mixer, 1);
    CHECK(!mixer.setWeight(&b, 0)); // already out
    CHECK(mixer.weight(&b) == 0);
}

// kMaxWeight is the top of the weight type, and mixes like any other weight.
void maxWeightMixes() {
    static_assert(Mixer::kMaxWeight == std::numeric_limits<std::uint8_t>::max());
    Counter a{4, 1};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&a, Mixer::kMaxWeight}}));
    CHECK(mixer.weight(&a) == Mixer::kMaxWeight);
    CHECK(pull(mixer, 0)[0] == static_cast<std::int32_t>(Mixer::kMaxWeight));
}

void weightAndSynced() {
    Counter a{4};
    Counter b{4};
    Mixer mixer{4};
    CHECK(mixer.synced()); // nothing published
    CHECK(mixer.weight(&a) == 0);

    CHECK(publish(mixer, {{&a, 1}}));
    CHECK(mixer.weight(&a) == 1); // the published layout, at once
    CHECK(!mixer.synced()); // not yet mixed
    pull(mixer, 0);
    CHECK(mixer.synced());
    CHECK(mixer.weight(&a) == 1);

    CHECK(publish(mixer, {{&a, 3}, {&b, 1}}));
    CHECK(mixer.weight(&a) == 3 && mixer.weight(&b) == 1);
    CHECK(!mixer.synced());
    pull(mixer, 1);
    CHECK(mixer.synced());
    pull(mixer, 2);
    CHECK(mixer.synced()); // stays so with no new publish

    // A failed edit publishes nothing.
    Counter c{4};
    CHECK(!mixer.setWeight(&c, 0));
    CHECK(mixer.synced());
    CHECK(mixer.weight(&a) == 3 && mixer.weight(&b) == 1 && mixer.weight(&c) == 0);
}

// The pool holds three layouts: the one the mixer may be reading, and two more.
// A layout is refilled only once a pull has used a newer one; until then a
// publish fails and changes nothing (weight(), synced() stay put).
void poolReusedOnlyAfterNewerSeen() {
    Counter a{4, 1};
    Counter b{4, 10};
    Counter c{4, 100};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&a, 1}}));
    CHECK(publish(mixer, {{&b, 1}})); // a's layout never mixed, still not free
    CHECK(!publish(mixer, {{&c, 1}})); // pool exhausted
    CHECK(!mixer.setWeight(&c, 1));
    CHECK(mixer.weight(&b) == 1 && mixer.weight(&c) == 0);
    CHECK(!mixer.synced());
    CHECK(pull(mixer, 0)[0] == 10); // the latest layout wins
    CHECK(mixer.synced());
    CHECK(mixer.weight(&b) == 1);

    // The pull used b's layout: the other two are free, b's is not.
    CHECK(publish(mixer, {{&c, 1}}));
    CHECK(publish(mixer, {{&a, 1}, {&c, 1}}));
    CHECK(!publish(mixer, {{&a, 2}})); // b's layout may still be in use
    CHECK(pull(mixer, 1)[0] == 1 + 100);
    CHECK(b.produced == 1);
}

// Changing the layout and mixing neither allocate nor free: the pool is
// reserved up front, and publish() and setWeight() only copy into it.
void noAllocationAfterConstruction() {
    std::deque<Counter> inputs;
    std::vector<Mixer::Entry> full;
    for (std::uint8_t i = 0; i < Mixer::kMaxInputs; ++i) {
        full.push_back({&inputs.emplace_back(4), 1});
    }
    const std::vector<Mixer::Entry> few{{&inputs[0], 2}, {&inputs[1], 1}};
    Mixer mixer{4};

    const std::uint64_t allocations = g_allocations;
    const std::uint64_t frees = g_frees;
    for (std::uint64_t tick = 0; tick < 6; tick += 3) {
        CHECK(mixer.publish(few));
        CHECK(mixer.pull(tick)[0] == 2 * static_cast<std::int32_t>(tick + 1) + static_cast<std::int32_t>(tick + 1));
        CHECK(mixer.publish(full));
        mixer.pull(tick + 1);
        CHECK(mixer.setWeight(&inputs[0], 0));
        CHECK(mixer.setWeight(&inputs[0], 3));
        mixer.pull(tick + 2);
    }
    CHECK(g_allocations == allocations && g_frees == frees);
}

// An input taken out of the layout published as version v may be destroyed once
// seenVersion() >= v: no pull reads it any more.
void removedInputReleasedOnceSeen() {
    Counter a{4, 1};
    std::optional<Counter> b{std::in_place, 4, 10};
    Mixer mixer{4};
    const std::uint64_t start = mixer.version();
    CHECK(mixer.seenVersion() == start); // nothing to wait for
    CHECK(publish(mixer, {{&a, 1}, {&*b, 1}}));
    CHECK(mixer.version() == start + 1);
    CHECK(pull(mixer, 0)[0] == 11);

    CHECK(publish(mixer, {{&a, 1}}));
    const std::uint64_t withoutB = mixer.version();
    CHECK(mixer.seenVersion() < withoutB); // the mixer may still read b
    CHECK(pull(mixer, 1)[0] == 2);
    CHECK(mixer.seenVersion() >= withoutB);
    b.reset(); // safe now
    CHECK(pull(mixer, 2)[0] == 3);
    CHECK(mixer.seenVersion() == withoutB);
}

// An invalid layout is refused whole: nothing is published, the mix goes on
// with the previous one.
void invalidLayoutRefused() {
    Counter a{4, 1};
    Counter b{4, 10};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&a, 1}}));
    pull(mixer, 0);
    const std::uint64_t version = mixer.version();

    CHECK(!publish(mixer, {{&a, 1}, {nullptr, 1}})); // null input
    CHECK(!publish(mixer, {{&a, 1}, {&b, 1}, {&a, 1}})); // duplicate: use weight 2
    CHECK(!publish(mixer, {{&a, 1}, {&b, 0}})); // weight 0: leave the input out
    CHECK(!mixer.setWeight(nullptr, 1));

    Counter wide{8};
    CHECK(!publish(mixer, {{&a, 1}, {&wide, 1}})); // frames() differs from the mixer's
    CHECK(!mixer.setWeight(&wide, 1));
    CHECK(!publish(mixer, {{&a, 1}, {&mixer, 1}})); // the mixer as its own input
    CHECK(!mixer.setWeight(&mixer, 1));
    CHECK(mixer.version() == version && mixer.synced());
    CHECK(mixer.weight(&a) == 1 && mixer.weight(&b) == 0);
    CHECK(pull(mixer, 1)[0] == 2);
    CHECK(b.produced == 0);
}

// A setWeight that changes nothing publishes nothing and takes no pool slot.
void unchangedWeightIsNoOp() {
    Counter a{4, 1};
    Counter b{4, 10};
    Counter c{4, 100};
    Mixer mixer{4};
    CHECK(mixer.setWeight(&a, 2));
    const std::uint64_t version = mixer.version();
    for (int i = 0; i < 5; ++i) {
        CHECK(mixer.setWeight(&a, 2)); // already 2
    }
    CHECK(mixer.version() == version);
    CHECK(publish(mixer, {{&a, 2}, {&b, 1}})); // the pool is still not used up
    CHECK(!publish(mixer, {{&c, 1}})); // two pending changes: now it is
    CHECK(pull(mixer, 0)[0] == 2 * 1 + 10);
}

// Removing an input from an exhausted pool fails and changes nothing.
void removeOnExhaustedPoolChangesNothing() {
    Counter a{4, 1};
    Counter b{4, 10};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&a, 1}}));
    pull(mixer, 0);
    CHECK(publish(mixer, {{&a, 1}, {&b, 1}}));
    CHECK(publish(mixer, {{&a, 3}, {&b, 1}}));
    const std::uint64_t version = mixer.version();
    CHECK(!mixer.setWeight(&a, 0)); // no free slot
    CHECK(mixer.weight(&a) == 3 && mixer.weight(&b) == 1);
    CHECK(mixer.version() == version);
    CHECK(pull(mixer, 1)[0] == 3 * 2 + 10);
    CHECK(mixer.setWeight(&a, 0)); // free again after the tick
    CHECK(pull(mixer, 2)[0] == 20); // b alone, its second chunk
}

// Control publishes twice while RT is mid-tick on a layout it has not
// acknowledged: the third publish fails, the layout in flight is untouched and
// finishes the tick, and the next tick uses the newest.
void publishMidTickKeepsInFlightLayout() {
    Spy spy{4};
    Counter other{4, 10};
    Mixer mixer{4};
    CHECK(publish(mixer, {{&spy, 1}}));
    pull(mixer, 0);

    bool first = false;
    bool second = false;
    bool third = true;
    spy.onProduce = [&] {
        first = publish(mixer, {{&spy, 1}, {&other, 1}});
        second = publish(mixer, {{&spy, 1}, {&other, 2}});
        third = publish(mixer, {{&other, 3}}); // would overwrite the one in flight
        spy.onProduce = nullptr;
    };
    CHECK(pull(mixer, 1)[0] == 5); // the layout it started with: spy only
    CHECK(first && second && !third);
    CHECK(other.produced == 0);
    CHECK(mixer.weight(&other) == 2 && !mixer.synced());
    CHECK(pull(mixer, 2)[0] == 5 + 2 * 10); // the newest
    CHECK(mixer.synced());
    CHECK(other.produced == 1);
}

// kMaxInputs bounds distinct inputs, in a published layout and through setWeight.
void distinctLimitWithWeights() {
    std::deque<Counter> inputs;
    std::vector<Mixer::Entry> layout;
    for (unsigned i = 0; i <= Mixer::kMaxInputs; ++i) {
        layout.push_back({&inputs.emplace_back(4), 1});
    }
    Mixer mixer{4};
    CHECK(!mixer.publish(layout)); // 129 distinct
    CHECK(mixer.weight(&inputs[0]) == 0);
    layout.pop_back();
    CHECK(mixer.publish(layout));
    pull(mixer, 0);
    CHECK(!mixer.setWeight(&inputs[Mixer::kMaxInputs], 1)); // 129th distinct
    CHECK(mixer.weight(&inputs[Mixer::kMaxInputs]) == 0);
    CHECK(mixer.setWeight(&inputs[0], 2)); // already in: weight 2
    CHECK(mixer.weight(&inputs[0]) == 2);
    CHECK(pull(mixer, 1)[0] == 2 * (Mixer::kMaxInputs + 1)); // chunk 2 each, one doubled
    CHECK(mixer.setWeight(&inputs[1], 0));
    pull(mixer, 2);
    CHECK(mixer.setWeight(&inputs[Mixer::kMaxInputs], 1)); // a slot is free again
    CHECK(mixer.weight(&inputs[Mixer::kMaxInputs]) == 1);
}

void weightedSaturation() {
    constexpr std::int32_t max = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t min = std::numeric_limits<std::int32_t>::min();
    Counter high{4, max};
    Counter low{4, min};
    Mixer up{4};
    Mixer down{4};
    Mixer back{4};
    CHECK(publish(up, {{&high, Mixer::kMaxWeight}}));
    CHECK(publish(down, {{&low, Mixer::kMaxWeight}}));
    CHECK(pull(up, 0)[0] == max); // 255 * max, saturated once
    CHECK(pull(down, 0)[0] == min);
    CHECK(publish(back, {{&high, 2}, {&low, 1}}));
    CHECK(pull(back, 0)[0] == max - 1); // 2 * max + min, unsaturated midway
}

// A layout of kMaxInputs distinct inputs, published before the first pull.
void mixerAcceptsFullLayoutBeforeFirstPull() {
    std::deque<Counter> inputs;
    std::vector<Mixer::Entry> layout;
    for (std::uint8_t i = 0; i < Mixer::kMaxInputs; ++i) {
        layout.push_back({&inputs.emplace_back(4), 1});
    }
    Mixer all{4};
    CHECK(all.publish(layout));
    CHECK(pull(all, 0)[0] == static_cast<std::int32_t>(Mixer::kMaxInputs));
    CHECK(std::all_of(inputs.begin(), inputs.end(), [](const Counter& c) { return c.produced == 1; }));
}

// The int64 accumulator saturates to int32 only once, after the whole sum.
void mixerSaturatesInt32() {
    constexpr std::int32_t max = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t min = std::numeric_limits<std::int32_t>::min();
    Counter high{4, max};
    Counter higher{4, max};
    Counter low{4, min};
    Counter lower{4, min};
    Mixer up{4};
    Mixer down{4};
    Mixer back{4};
    CHECK(publish(up, {{&high, 1}, {&higher, 1}}));
    CHECK(publish(down, {{&low, 1}, {&lower, 1}}));
    CHECK(publish(back, {{&high, 1}, {&higher, 1}, {&low, 1}}));
    CHECK(pull(up, 0)[0] == max);
    CHECK(pull(down, 0)[0] == min);
    CHECK(pull(back, 0)[0] == max - 1); // max + max + min, not clipped midway

    Subtractor minus{&down, &high}; // min - max saturates, no overflow
    CHECK(pull(minus, 0)[0] == min);
}

// A mixer of mixers whose sums are past int16 is still exact.
void nestedMixersExact() {
    Counter a{4, 30000};
    Counter b{4, 30000};
    Counter c{4, -30000};
    Mixer up{4};
    Mixer down{4};
    Mixer outer{4};
    CHECK(publish(up, {{&a, 1}, {&b, 1}}));
    CHECK(publish(down, {{&c, 1}}));
    CHECK(publish(outer, {{&up, 2}}));
    CHECK(pull(outer, 0)[0] == 2 * 60000);
    CHECK(publish(outer, {{&up, 2}, {&down, 1}, {&a, 1}}));
    // up (chunk 120000) at weight 2, down's first chunk -30000, a's chunk 60000.
    CHECK(pull(outer, 1)[0] == 2 * 120000 - 30000 + 60000);
}

// Mix-minus for three participants: one mixer of everyone, one subtractor per
// listener. Each input is consumed once per tick however many pull it.
void mixMinus() {
    Counter a{4, 1};
    Counter b{4, 10};
    Counter c{4, 100};
    Mixer all{4};
    CHECK(publish(all, {{&a, 1}, {&b, 1}, {&c, 1}}));
    Subtractor forA{&all, &a};
    Subtractor forB{&all, &b};
    Subtractor forC{&all, &c};

    for (std::uint64_t tick = 0; tick < 3; ++tick) {
        const auto n = static_cast<std::int32_t>(tick + 1);
        CHECK(pull(forA, tick)[0] == 10 * n + 100 * n);
        CHECK(pull(forB, tick)[0] == 1 * n + 100 * n);
        CHECK(pull(forC, tick)[0] == 1 * n + 10 * n);
    }
    CHECK(a.produced == 3 && b.produced == 3 && c.produced == 3);
}

// The full mix is past int16, but each listener's mix-minus is exact.
void mixMinusExactWhenSumClips() {
    Counter a{4, 32000};
    Counter b{4, 2000};
    Mixer all{4};
    CHECK(publish(all, {{&a, 1}, {&b, 1}}));
    Subtractor forA{&all, &a};
    Subtractor forB{&all, &b};
    CHECK(pull(all, 0)[0] == 34000);
    CHECK(pull(forA, 0)[0] == 2000);
    CHECK(pull(forB, 0)[0] == 32000);

    // What is sent: only the full mix clips.
    CHECK(toL16(pull(all, 0)[0]) == 32767);
    CHECK(toL16(pull(forA, 0)[0]) == 2000);
    CHECK(toL16(pull(forB, 0)[0]) == 32000);
}

// Subtractor needs only an Input as the sum, not a Mixer.
void subtractsFromAnyInput() {
    Counter sum{4, 100};
    Counter own{4, 7};
    Subtractor minus{&sum, &own};
    CHECK(pull(minus, 0)[0] == 93);
    CHECK(pull(minus, 1)[0] == 186);
}

// Pulled audio saturates to int16 on the way out, in-range samples are left
// alone, and the input is still pulled once per tick.
void toL16OfPulledAudio() {
    Counter hot{4, 34000};
    Counter cold{4, -40000};
    Counter top{4, 32767};
    Counter bottom{4, -32768};
    Counter fine{4, 1234};
    CHECK(fine.frames() == 4);
    for (std::int32_t s : pull(hot, 0)) {
        CHECK(toL16(s) == 32767);
    }
    for (std::int32_t s : pull(cold, 0)) {
        CHECK(toL16(s) == -32768);
    }
    CHECK(toL16(pull(top, 0)[0]) == 32767);
    CHECK(toL16(pull(bottom, 0)[0]) == -32768);
    for (std::int32_t s : pull(fine, 0)) {
        CHECK(toL16(s) == 1234);
    }
    CHECK(toL16(pull(fine, 0)[0]) == 1234);
    CHECK(fine.produced == 1);
    CHECK(toL16(pull(fine, 1)[0]) == 2468);
    CHECK(fine.produced == 2);
}

// One L16 RTP sample: saturated, big-endian.
void writesBigEndianL16() {
    const auto bytes = [](std::int32_t sample) {
        std::array<std::uint8_t, 2> out{};
        writeL16BigEndian(sample, out.data());
        return out;
    };
    using Bytes = std::array<std::uint8_t, 2>;
    CHECK(bytes(1234) == (Bytes{0x04, 0xD2}));
    CHECK(bytes(-1) == (Bytes{0xFF, 0xFF}));
    CHECK(bytes(34000) == (Bytes{0x7F, 0xFF}));
    CHECK(bytes(-40000) == (Bytes{0x80, 0x00}));
}

void toL16Saturates() {
    CHECK(toL16(34000) == 32767);
    CHECK(toL16(-40000) == -32768);
    CHECK(toL16(32767) == 32767);
    CHECK(toL16(-32768) == -32768);
    CHECK(toL16(0) == 0);
    CHECK(toL16(1234) == 1234);
    CHECK(toL16(std::numeric_limits<std::int32_t>::max()) == 32767);
    CHECK(toL16(std::numeric_limits<std::int32_t>::min()) == -32768);
}

void toInt32Saturates() {
    constexpr std::int32_t max = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t min = std::numeric_limits<std::int32_t>::min();
    CHECK(toInt32(std::int64_t{max} + 1) == max);
    CHECK(toInt32(std::numeric_limits<std::int64_t>::max()) == max);
    CHECK(toInt32(std::int64_t{min} - 1) == min);
    CHECK(toInt32(std::numeric_limits<std::int64_t>::min()) == min);
    CHECK(toInt32(max) == max);
    CHECK(toInt32(min) == min);
    CHECK(toInt32(0) == 0);
    CHECK(toInt32(-1) == -1);
    CHECK(toInt32(123456) == 123456);
}

void parsePort() {
    CHECK(parse_port("1") == 1);
    CHECK(parse_port("5004") == 5004);
    CHECK(parse_port("65535") == 65535);
    CHECK(!parse_port("0"));
    CHECK(!parse_port("65536"));
    CHECK(!parse_port("99999999999"));
    CHECK(!parse_port(""));
    CHECK(!parse_port("abc"));
    CHECK(!parse_port("80x"));
    CHECK(!parse_port("-1"));
    CHECK(!parse_port(" 80"));
}

void takesLeadingFlag() {
    char program[] = "prog", flag[] = "--config", file[] = "a.hcl", rest[] = "x";
    char* withFile[] = {program, flag, file, rest};
    int argc = 4;
    char** argv = withFile;
    const auto taken = takeLeadingFlag(argc, argv, "--config");
    CHECK(taken && taken->value == "a.hcl" && !taken->error);
    CHECK(argc == 2 && argv[0] == std::string_view{"prog"} && argv[1] == std::string_view{"x"});

    char* withoutFile[] = {program, flag};
    argc = 2;
    argv = withoutFile;
    const auto missing = takeLeadingFlag(argc, argv, "--config");
    CHECK(missing && missing->error == "--config needs a file" && argc == 2);

    char* otherFlag[] = {program, rest};
    argc = 2;
    argv = otherFlag;
    CHECK(!takeLeadingFlag(argc, argv, "--config") && argc == 2);
}

} // namespace

int main() {
    toL16Saturates();
    toInt32Saturates();
    parsePort();
    takesLeadingFlag();
    cachedPerTick();
    mixes();
    mixerAcceptsFullLayoutBeforeFirstPull();
    weightTwoDoublesInput();
    setWeightEditsLayout();
    removeUnknownFails();
    maxWeightMixes();
    weightAndSynced();
    poolReusedOnlyAfterNewerSeen();
    noAllocationAfterConstruction();
    removedInputReleasedOnceSeen();
    invalidLayoutRefused();
    unchangedWeightIsNoOp();
    removeOnExhaustedPoolChangesNothing();
    publishMidTickKeepsInFlightLayout();
    distinctLimitWithWeights();
    weightedSaturation();
    sumsUnclipped();
    mixerSumIsUnclipped();
    nestedMixersExact();
    mixMinus();
    mixMinusExactWhenSumClips();
    subtractsFromAnyInput();
    mixerSaturatesInt32();
    toL16OfPulledAudio();
    writesBigEndianL16();
    std::cout << "buffers: all passed\n";
    return 0;
}
