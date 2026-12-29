#pragma once

#include "rtp/UdpSocket.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <optional>
#include <thread>

// The latest endpoint, written by one thread and read by one other, without locks.
// The writer never waits; the reader retries while a write is in progress.
class EndpointCell {
  public:
    // Writer thread.
    void store(const UdpEndpoint& endpoint) {
        std::array<std::uint64_t, kWordCount> nextWords{};
        std::memcpy(nextWords.data(), endpoint.storage.data(), sizeof(nextWords));
        const std::uint32_t sequence = sequence_.load(std::memory_order_relaxed);
        sequence_.store(sequence + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t wordIndex = 0; wordIndex < kWordCount; ++wordIndex) {
            words_[wordIndex].store(nextWords[wordIndex], std::memory_order_relaxed);
        }
        length_.store(endpoint.length, std::memory_order_relaxed);
        sequence_.store(sequence + 2, std::memory_order_release);
    }

    // Reader thread. Empty until the first store.
    std::optional<UdpEndpoint> load() const {
        while (true) {
            const std::uint32_t sequenceBefore = sequence_.load(std::memory_order_acquire);
            if (sequenceBefore % 2 == 1) {
                std::this_thread::yield();
                continue;
            }
            std::array<std::uint64_t, kWordCount> readWords{};
            for (std::size_t wordIndex = 0; wordIndex < kWordCount; ++wordIndex) {
                readWords[wordIndex] = words_[wordIndex].load(std::memory_order_relaxed);
            }
            const std::uint32_t readLength = length_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) != sequenceBefore) {
                continue;
            }
            if (readLength == 0) {
                return std::nullopt;
            }
            UdpEndpoint endpoint;
            std::memcpy(endpoint.storage.data(), readWords.data(), sizeof(readWords));
            endpoint.length = readLength;
            return endpoint;
        }
    }

  private:
    static constexpr std::size_t kWordCount = sizeof(UdpEndpoint::storage) / sizeof(std::uint64_t);

    std::atomic<std::uint32_t> sequence_{0};
    std::array<std::atomic<std::uint64_t>, kWordCount> words_{};
    std::atomic<std::uint32_t> length_{0};
};
