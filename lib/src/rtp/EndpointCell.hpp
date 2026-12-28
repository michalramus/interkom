#pragma once

#include "rtp/RtpDemuxReceiver.hpp"

#include <algorithm>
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
    // Writer thread. Skips the write when the endpoint did not change.
    void store(const UdpEndpoint& endpoint) {
        const std::array<std::uint64_t, kWordCount> nextWords = convertToWords(endpoint);
        const std::uint32_t nextLength = std::min<std::uint32_t>(endpoint.length, kStoredBytes);
        if (writerLength_ == nextLength && writerWords_ == nextWords) {
            return;
        }
        writerWords_ = nextWords;
        writerLength_ = nextLength;
        const std::uint32_t sequence = sequence_.load(std::memory_order_relaxed);
        sequence_.store(sequence + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t wordIndex = 0; wordIndex < kWordCount; ++wordIndex) {
            words_[wordIndex].store(nextWords[wordIndex], std::memory_order_relaxed);
        }
        length_.store(nextLength, std::memory_order_relaxed);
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
            std::memcpy(endpoint.storage.data(), readWords.data(), kStoredBytes);
            endpoint.length = readLength;
            return endpoint;
        }
    }

  private:
    static constexpr std::size_t kWordCount = 4;
    static constexpr std::uint32_t kStoredBytes = kWordCount * sizeof(std::uint64_t); // holds a sockaddr_in6

    static std::array<std::uint64_t, kWordCount> convertToWords(const UdpEndpoint& endpoint) {
        std::array<std::uint64_t, kWordCount> words{};
        std::memcpy(words.data(), endpoint.storage.data(), std::min<std::size_t>(endpoint.length, kStoredBytes));
        return words;
    }

    std::atomic<std::uint32_t> sequence_{0};
    std::array<std::atomic<std::uint64_t>, kWordCount> words_{};
    std::atomic<std::uint32_t> length_{0};
    // Writer thread only.
    std::array<std::uint64_t, kWordCount> writerWords_{};
    std::uint32_t writerLength_ = 0;
};
