// WakeSignal: a signal wakes the waiter, a timeout reports false.

#include "check.hpp"
#include "client/WakeSignal.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

namespace {

using namespace std::chrono_literals;

void timesOutWithoutSignal() {
    WakeSignal wakeSignal;
    const auto start = std::chrono::steady_clock::now();
    CHECK(!wakeSignal.waitUntil(start + 20ms));
    CHECK(std::chrono::steady_clock::now() - start >= 15ms);
}

void keepsEarlierSignals() {
    WakeSignal wakeSignal;
    wakeSignal.signal();
    wakeSignal.signal();
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    CHECK(wakeSignal.waitUntil(deadline));
    CHECK(wakeSignal.waitUntil(deadline));
    CHECK(!wakeSignal.waitUntil(std::chrono::steady_clock::now() + 10ms));
}

void wakesWaiterBeforeDeadline() {
    WakeSignal wakeSignal;
    std::atomic<bool> hasWoken{false};
    std::chrono::steady_clock::duration waited{};
    std::thread waiter([&] {
        const auto start = std::chrono::steady_clock::now();
        hasWoken = wakeSignal.waitUntil(start + 5s);
        waited = std::chrono::steady_clock::now() - start;
    });
    std::this_thread::sleep_for(20ms);
    wakeSignal.signal();
    waiter.join();
    CHECK(hasWoken);
    CHECK(waited < 2s);
}

} // namespace

int main() {
    timesOutWithoutSignal();
    keepsEarlierSignals();
    wakesWaiterBeforeDeadline();
    std::cout << "wake_signal: all tests passed\n";
    return 0;
}
