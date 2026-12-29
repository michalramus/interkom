#pragma once

#include "control/ControlTypes.hpp"
#include "control/PeerRef.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <variant>

namespace control {

struct ResponseCacheConfig {
    std::chrono::milliseconds entryLifetime{10000};
    std::size_t maxEntriesPerOwner = 64;
};

// Who a cached response belongs to: a session, or a peer for requests without ids.
using CacheOwner = std::variant<SessionKey, PeerRef>;

// The responses a side sent, so a duplicate request gets the same bytes again.
class ResponseCache {
public:
    explicit ResponseCache(ResponseCacheConfig config = {}) : config_(config) {}

    // The cached response text, or nothing if absent or expired.
    std::optional<std::string> findResponse(const CacheOwner& owner, std::uint32_t frameId, SteadyTime now);
    // Stores a sent response; the owner's oldest entry goes when it is full.
    void storeResponse(const CacheOwner& owner, std::uint32_t frameId, std::string responseText, SteadyTime now);
    // Makes this the client's current instance; a different one drops the entries of every other instance.
    void acceptInstance(const SessionKey& session);
    // Drops expired entries of every owner.
    void dropExpired(SteadyTime now);
    std::size_t getEntryCount() const;

private:
    struct Entry {
        std::uint32_t frameId = 0;
        std::string responseText;
        SteadyTime storedTime;
    };

    void dropExpiredEntries(std::deque<Entry>& ownerEntries, SteadyTime now) const;

    ResponseCacheConfig config_;
    std::map<CacheOwner, std::deque<Entry>> entriesByOwner_;
    std::map<std::string, std::string> currentInstanceByClientId_;
};

} // namespace control
