#include "control/ResponseCache.hpp"

#include <utility>

namespace control {

std::optional<std::string> ResponseCache::findResponse(const CacheOwner& owner, std::uint32_t frameId, SteadyTime now) {
    auto ownerIt = entriesByOwner_.find(owner);
    if (ownerIt == entriesByOwner_.end()) return std::nullopt;
    dropExpiredEntries(ownerIt->second, now);
    for (const Entry& entry : ownerIt->second) {
        if (entry.frameId == frameId) return entry.responseText;
    }
    return std::nullopt;
}

void ResponseCache::storeResponse(const CacheOwner& owner, std::uint32_t frameId, std::string responseText, SteadyTime now) {
    std::deque<Entry>& ownerEntries = entriesByOwner_[owner];
    dropExpiredEntries(ownerEntries, now);
    while (!ownerEntries.empty() && ownerEntries.size() >= config_.maxEntriesPerOwner) ownerEntries.pop_front();
    ownerEntries.push_back(Entry{frameId, std::move(responseText), now});
}

void ResponseCache::acceptInstance(const SessionKey& session) {
    auto currentIt = currentInstanceByClientId_.find(session.clientId);
    if (currentIt != currentInstanceByClientId_.end() && currentIt->second == session.instance) return;
    currentInstanceByClientId_[session.clientId] = session.instance;
    for (auto ownerIt = entriesByOwner_.begin(); ownerIt != entriesByOwner_.end();) {
        const auto* ownerSession = std::get_if<SessionKey>(&ownerIt->first);
        bool isOtherInstance = ownerSession != nullptr && ownerSession->clientId == session.clientId && ownerSession->instance != session.instance;
        ownerIt = isOtherInstance ? entriesByOwner_.erase(ownerIt) : std::next(ownerIt);
    }
}

void ResponseCache::dropExpired(SteadyTime now) {
    for (auto ownerIt = entriesByOwner_.begin(); ownerIt != entriesByOwner_.end();) {
        dropExpiredEntries(ownerIt->second, now);
        ownerIt = ownerIt->second.empty() ? entriesByOwner_.erase(ownerIt) : std::next(ownerIt);
    }
}

std::size_t ResponseCache::getEntryCount() const {
    std::size_t entryCount = 0;
    for (const auto& [owner, ownerEntries] : entriesByOwner_) entryCount += ownerEntries.size();
    return entryCount;
}

// Entries are stored in time order, so expired ones sit at the front.
void ResponseCache::dropExpiredEntries(std::deque<Entry>& ownerEntries, SteadyTime now) const {
    while (!ownerEntries.empty() && now - ownerEntries.front().storedTime >= config_.entryLifetime) ownerEntries.pop_front();
}

} // namespace control
