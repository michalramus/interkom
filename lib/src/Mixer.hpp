#pragma once

#include "Input.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <vector>

// Sums its inputs into one chunk, each times its weight / kUnityWeight, rounded.
// Being an Input itself, mixers nest.
//
// The sum is not clipped: it is accumulated in int64 and only saturated to
// int32, which no real mix reaches. Headroom: 128 full-scale inputs at the
// maximum weight peak at 2^23 per level, far within int32.
// Clipping to int16 happens on the way out (RtpPacketizer, Speaker).
//
// Mix-minus is one Mixer of everyone plus a Subtractor per listener, which
// takes the listener's own input back out of the sum, exactly.
//
// Layout: the list of Entry {input, weight} being mixed. Each input appears at
// most once; its gain is weight (1..kMaxWeight) / kUnityWeight. kMaxInputs
// bounds distinct inputs. The layout changes as a whole, by publishing a new one.
//
// Threads. Two of them: one control thread calls everything public; the
// thread that pulls the mixer (RT) runs produce(). The RT side never allocates,
// frees, locks or waits.
// - The mixer keeps a fixed pool of kLayouts layout vectors, each reserved to
//   kMaxInputs when the mixer is built; only the control thread writes them, so
//   no layout change allocates or frees.
// - publish() / setWeight() copy into a FREE pool vector, give it the next
//   version and expose it to RT through one atomic pointer (release). Each
//   produce() reads that pointer at the start of its tick (acquire), mixes with
//   it, and afterwards stores the version it used (release): seenVersion().
// - A pool vector is free again once seenVersion() is newer than its version:
//   RT has since read a newer layout, and only ever reads the newest. With
//   kLayouts = 3, control can publish twice between two ticks; a third publish
//   fails (nothing changes) until the next tick. Retry after synced().
//
// Lifetimes. Inputs are not owned. An input left out of the layout published
// as version v may be destroyed (on the control thread) once seenVersion() >= v,
// provided nothing else pulls it; that needs a tick to be produced. The mixer
// itself is destroyed on the control thread once nothing pulls it any more
// (e.g. its parent's layout without it has been seen).
// A mixer nobody pulls never advances seenVersion(), so do not wait on it: once
// the mixer is no longer pulled (its removal acknowledged by its own parent, or
// the mixing thread stopped), its inputs may be destroyed together with it,
// without seenVersion() reaching version().
class Mixer final : public Input {
  public:
    static constexpr std::uint8_t kMaxInputs{128}; // distinct inputs per layout
    static_assert(kMaxInputs > 0);
    static constexpr std::uint8_t kMaxWeight{255}; // per input
    static_assert(kMaxWeight > 0);
    static constexpr std::uint8_t kUnityWeight{128}; // gain 1.0

    struct Entry {
        Input* input = nullptr;
        std::uint8_t weight = 0; // 1..kMaxWeight
    };

    // framesPerChunk must fit uint16 (debug-asserted by narrowed(), a plain cast
    // in release): pass AudioConfig::framesPerChunk of a validated config.
    explicit Mixer(std::uint32_t framesPerChunk);

    // Control thread. Publishes a copy of layout as the next version (the mix
    // starts empty). False, nothing published, if the layout holds a null input,
    // an input twice, a weight 0 or more than kMaxInputs entries, or if no pool
    // vector is free yet (see Threads). Also false for an input whose frames()
    // differs from the mixer's, or for the mixer itself; longer cycles are for
    // the graph builder to rule out. "No free vector" is transient: two changes
    // may be pending between ticks (the pool of 3 is deliberate), so the caller
    // retries after synced().
    bool publish(std::span<const Entry> layout);

    // Control thread. Publishes the latest layout with input's weight changed;
    // 0 takes the input out. False, nothing published, if input is null, absent
    // with weight 0, new with kMaxInputs already in, no pool vector is free
    // (retry after synced(), as publish), or input is the mixer itself or has
    // another frames(). True without publishing when the weight is unchanged.
    bool setWeight(Input* input, std::uint8_t weight);

    // Control thread. Weight in the latest PUBLISHED layout (0 if absent),
    // whether or not RT mixes with it yet.
    [[nodiscard]] std::uint8_t weight(const Input* input) const;

    // Control thread. True when the next publish() or setWeight() finds a free pool vector.
    [[nodiscard]] bool canPublish() const;

    // Control thread. True when RT has mixed with the latest published layout;
    // the mix then is exactly what weight() reports.
    [[nodiscard]] bool synced() const;

    // Control thread. Version of the latest published layout, and of the one RT
    // last mixed with (seenVersion() <= version()). Both only grow.
    [[nodiscard]] std::uint64_t version() const;
    [[nodiscard]] std::uint64_t seenVersion() const;

  protected:
    const std::int32_t* produce() override;

  private:
    struct Layout {
        std::vector<Entry> entries; // capacity kMaxInputs
        std::uint64_t version = 0; // 0: never published
    };
    static constexpr std::uint8_t kLayouts{3}; // pool size
    static constexpr int kUnityShift{7}; // divides the weighted sum by kUnityWeight
    static_assert((1 << kUnityShift) == kUnityWeight);

    [[nodiscard]] bool isInputValid(const Input* input) const; // non-null, not this, same frames()
    [[nodiscard]] const Layout& getLatestPublishedLayout() const; // control thread
    Layout* findFreeLayout(); // nullptr if none
    void makeCurrent(Layout& layout);

    // Control thread writes; RT only reads the one current_ points to. current_
    // is the single record of the latest published layout: control stores it
    // (release), RT loads it (acquire) at the start of each tick.
    std::array<Layout, kLayouts> layouts_{};
    std::atomic<const Layout*> current_{nullptr}; // the latest published layout
    std::atomic<std::uint64_t> seen_{0}; // version RT last mixed with
    static_assert(std::atomic<const Layout*>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

    // RT only.
    std::vector<std::int64_t> acc_; // per-frame sums of this tick, zeroed each tick
    std::vector<std::int32_t> sum_; // acc_ saturated: the chunk handed out
};
