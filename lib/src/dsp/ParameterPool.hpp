#pragma once

#include <array>
#include <atomic>
#include <cstdint>

// Hands whole parameter sets from the control thread to the RT thread.
// Same scheme as Mixer's layouts: three slots, an atomic pointer to the latest
// published one and the version RT last took; RT never allocates, locks or waits.
// A slot is rewritten only once RT has taken a newer version, so control can
// publish twice between two ticks; a third publish fails until the next tick.
template <class Parameters>
class ParameterPool {
  public:
    ParameterPool() {
        slots_[0].version = 1;
        latest_.store(&slots_[0], std::memory_order_release);
    }

    // Control thread. Publishes a copy; false, nothing changed, if no slot is free yet.
    bool publish(const Parameters& parameters) {
        const std::uint64_t seenVersion = seen_.load(std::memory_order_acquire);
        const Slot* latestSlot = latest_.load(std::memory_order_relaxed);
        for (Slot& slot : slots_) {
            if (&slot != latestSlot && slot.version < seenVersion) {
                slot.parameters = parameters;
                slot.version = latestSlot->version + 1;
                latest_.store(&slot, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

    // Control thread. The latest published parameters.
    [[nodiscard]] const Parameters& getLatest() const {
        return latest_.load(std::memory_order_relaxed)->parameters;
    }

    // Control thread. True when RT has taken the latest published parameters.
    [[nodiscard]] bool isSynced() const {
        return seen_.load(std::memory_order_acquire) == latest_.load(std::memory_order_relaxed)->version;
    }

    // RT thread. The latest parameters, valid until the next acquire().
    const Parameters& acquire() {
        const Slot* latestSlot = latest_.load(std::memory_order_acquire);
        seen_.store(latestSlot->version, std::memory_order_release);
        return latestSlot->parameters;
    }

  private:
    struct Slot {
        Parameters parameters{};
        std::uint64_t version = 0; // 0: never published
    };

    std::array<Slot, 3> slots_{};
    std::atomic<const Slot*> latest_{nullptr};
    std::atomic<std::uint64_t> seen_{1}; // version RT last took
    static_assert(std::atomic<const Slot*>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
};
