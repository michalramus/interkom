#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#else
#include <semaphore>
#endif

// Wakes a waiting thread; every signal() lets one wait through. signal() never allocates or locks.
// One thread waits.
class WakeSignal {
  public:
#ifdef __APPLE__
    WakeSignal() : semaphore_(dispatch_semaphore_create(0)) {}
    ~WakeSignal() {
        dispatch_release(semaphore_);
    }

    void signal() {
        dispatch_semaphore_signal(semaphore_);
    }

    // True if signalled, false if the deadline came first.
    bool waitUntil(std::chrono::steady_clock::time_point deadline) {
        const auto remaining = deadline - std::chrono::steady_clock::now();
        const auto remainingNs =
            std::max<std::int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count(), 0);
        return dispatch_semaphore_wait(semaphore_, dispatch_time(DISPATCH_TIME_NOW, remainingNs)) == 0;
    }

  private:
    dispatch_semaphore_t semaphore_;
#else
    void signal() {
        semaphore_.release();
    }

    // True if signalled, false if the deadline came first.
    bool waitUntil(std::chrono::steady_clock::time_point deadline) {
        return semaphore_.try_acquire_until(deadline);
    }

  private:
    std::counting_semaphore<> semaphore_{0};
#endif

  public:
    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;
};
