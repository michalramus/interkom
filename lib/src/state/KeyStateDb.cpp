#include "state/KeyStateDb.hpp"

#include "config/ConfigCommon.hpp"

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>

namespace v2 {

namespace {

using hcl::Block;
using hcl::BlockPath;

constexpr int kMaxVolumePercent = 200;

std::string formatLabeled(const std::string& type, const std::string& label) { return type + " \"" + label + "\""; }

std::optional<std::string> checkOneLabel(const std::string& sourceName, const Block& block) {
    if (block.labels.size() == 1) {
        return std::nullopt;
    }
    return formatConfigError(sourceName, block.line, "block '" + block.type + "' needs exactly one label");
}

std::optional<std::string> toError(const std::optional<hcl::HclError>& error) {
    if (!error) {
        return std::nullopt;
    }
    return error->message;
}

KeyStateError makeError(KeyStateError::Kind kind, std::string message) { return {kind, std::move(message)}; }

template <class Entries>
auto findEntry(Entries& entries, const std::string& target) {
    return std::find_if(entries.begin(), entries.end(), [&](const auto& entry) { return entry.first == target; });
}

std::optional<std::string> readKeyBlock(const std::string& sourceName, const std::string& clientContext, const Block& block,
                                        std::vector<std::pair<std::string, KeyState>>& entries) {
    if (auto error = checkOneLabel(sourceName, block)) return error;
    const std::string& target = block.labels[0];
    if (findEntry(entries, target) != entries.end()) {
        return formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("key", target) + " in " + clientContext);
    }
    KeyState state;
    ConfigReader reader(sourceName, block.body, clientContext + " " + formatLabeled("key", target));
    state.hasHear = block.body.findAttribute("hear") != nullptr;
    state.hasTalk = block.body.findAttribute("talk") != nullptr;
    reader.readBool("hear", state.hear);
    reader.readBool("talk", state.talk);
    reader.readBool("adhoc", state.isAdhoc);
    std::uint32_t volume = static_cast<std::uint32_t>(state.volume);
    reader.readUint("volume", volume);
    if (volume > kMaxVolumePercent) {
        reader.setError(block.body.findAttribute("volume")->line, "attribute 'volume' must be 0 to 200");
    }
    if (auto error = reader.finish({})) return error;
    state.volume = static_cast<int>(volume);
    entries.emplace_back(target, state);
    return std::nullopt;
}

// Writes a key entry; only attributes that differ from the old state, or all for a new entry.
std::optional<std::string> writeKey(hcl::HclDocument& document, const BlockPath& keyPath, const KeyState& nextState,
                                    const KeyState* previousState) {
    if (previousState == nullptr || !previousState->hasHear || previousState->hear != nextState.hear) {
        if (auto error = toError(document.setAttribute(keyPath, "hear", hcl::Value(nextState.hear)))) return error;
    }
    if (previousState == nullptr || !previousState->hasTalk || previousState->talk != nextState.talk) {
        if (auto error = toError(document.setAttribute(keyPath, "talk", hcl::Value(nextState.talk)))) return error;
    }
    if (previousState == nullptr || previousState->volume != nextState.volume) {
        if (auto error = toError(document.setAttribute(keyPath, "volume", hcl::Value(nextState.volume)))) return error;
    }
    const bool wasAdhoc = previousState != nullptr && previousState->isAdhoc;
    if (nextState.isAdhoc && !wasAdhoc) {
        if (auto error = toError(document.setAttribute(keyPath, "adhoc", hcl::Value(true)))) return error;
    }
    if (!nextState.isAdhoc && wasAdhoc && document.findBody(keyPath)->findAttribute("adhoc") != nullptr) {
        if (auto error = toError(document.removeAttribute(keyPath, "adhoc"))) return error;
    }
    return std::nullopt;
}

std::optional<std::string> writeStringAttribute(hcl::HclDocument& document, const BlockPath& path, const char* name,
                                                const std::string& value, const std::string* previousValue) {
    if (previousValue != nullptr && *previousValue == value) {
        return std::nullopt;
    }
    return toError(document.setAttribute(path, name, hcl::Value(value)));
}

std::optional<std::string> writeUnknown(hcl::HclDocument& document, const BlockPath& path, const UnknownClientState& nextState,
                                        const UnknownClientState* previousState) {
    if (auto error = writeStringAttribute(document, path, "firstSeen", nextState.firstSeen,
                                          previousState ? &previousState->firstSeen : nullptr)) return error;
    if (auto error = writeStringAttribute(document, path, "lastSeen", nextState.lastSeen,
                                          previousState ? &previousState->lastSeen : nullptr)) return error;
    if (auto error = writeStringAttribute(document, path, "link", nextState.link,
                                          previousState ? &previousState->link : nullptr)) return error;
    return writeStringAttribute(document, path, "type", nextState.type, previousState ? &previousState->type : nullptr);
}

std::string getLabel(const std::map<std::string, std::string>& labels, const std::string& id) {
    const auto foundLabel = labels.find(id);
    return foundLabel == labels.end() ? id : foundLabel->second;
}

bool hasAdhocDefault(const KeyState& state, TargetKind kind) {
    const KeyState defaultState = getAdhocDefault(kind);
    return state.hear == defaultState.hear && state.talk == defaultState.talk;
}

// The entries of the client that are adhoc keys now: not configured, adhoc, and a target of the config.
bool isLiveAdhocEntry(const ServerSettings& settings, const ClientEntry& client, const std::string& target,
                      const KeyState& state) {
    return state.isAdhoc && client.findKey(target) == nullptr && target != client.name &&
           settings.findTargetKind(target).has_value();
}

using ClientEntries = std::vector<std::pair<std::string, KeyState>>;

// The stored state with a missing hear or talk filled from the key's start value, or the adhoc default.
KeyState getResolvedState(const ServerSettings& settings, const ClientEntry& client, const std::string& target,
                          KeyState state) {
    if (state.hasHear && state.hasTalk) {
        return state;
    }
    KeyState startState = getAdhocDefault(settings.findTargetKind(target).value_or(TargetKind::Group));
    if (const KeyEntry* configKey = client.findKey(target)) {
        startState.hear = configKey->autoJoin;
        startState.talk = configKey->autoTalk;
    }
    if (!state.hasHear) state.hear = startState.hear;
    if (!state.hasTalk) state.talk = startState.talk;
    state.hasHear = true;
    state.hasTalk = true;
    return state;
}

// Targets present in both lists, in the order of the first.
std::vector<std::string> getCommonTargets(const ClientEntries& orderedEntries, const ClientEntries& otherEntries) {
    std::vector<std::string> targets;
    for (const auto& [target, state] : orderedEntries) {
        if (findEntry(otherEntries, target) != otherEntries.end()) targets.push_back(target);
    }
    return targets;
}

// Writes the entry changes of one client; entries that changed place are removed and appended.
std::optional<std::string> writeClientEntries(hcl::HclDocument& document, const BlockPath& clientPath,
                                              const ClientEntries& previousEntries, const ClientEntries& nextEntries,
                                              bool& isChanged) {
    const auto getKeyPath = [&](const std::string& target) {
        BlockPath keyPath = clientPath;
        keyPath.push_back({"key", {target}});
        return keyPath;
    };
    const std::vector<std::string> previousOrder = getCommonTargets(previousEntries, nextEntries);
    const std::vector<std::string> nextOrder = getCommonTargets(nextEntries, previousEntries);
    std::set<std::string> movedTargets;
    const auto mismatch = std::mismatch(previousOrder.begin(), previousOrder.end(), nextOrder.begin());
    movedTargets.insert(mismatch.second, nextOrder.end());
    for (const auto& [target, state] : previousEntries) {
        if (findEntry(nextEntries, target) == nextEntries.end() || movedTargets.count(target) > 0) {
            if (auto error = toError(document.removeBlock(getKeyPath(target)))) return error;
            isChanged = true;
        }
    }
    for (const auto& [target, nextState] : nextEntries) {
        const auto previousEntry = findEntry(previousEntries, target);
        const bool isNew = previousEntry == previousEntries.end() || movedTargets.count(target) > 0;
        if (!isNew && previousEntry->second == nextState) {
            continue;
        }
        if (isNew) {
            if (auto error = toError(document.addBlock(clientPath, "key", {target}))) return error;
        }
        if (auto error = writeKey(document, getKeyPath(target), nextState, isNew ? nullptr : &previousEntry->second)) {
            return error;
        }
        isChanged = true;
    }
    return std::nullopt;
}

} // namespace

KeyRemoval removeConfigKeyKeepingState(KeyStateDb& db, const std::string& configPath, const std::string& clientName,
                                       const std::string& target, const DocumentSaveFunction& saveFunction) {
    KeyRemoval removal;
    hcl::ParseResult previousConfig = hcl::HclDocument::loadFile(configPath);
    removal.configEdit = removeConfigKey(configPath, clientName, target, saveFunction);
    if (!removal.configEdit.isOk()) return removal;
    removal.stateError = db.demoteKey(*removal.configEdit.previousSettings, clientName, target);
    if (!removal.stateError || db.hasAppliedLastWrite()) return removal;
    std::optional<hcl::HclError> revertError =
        previousConfig.isOk() ? (saveFunction ? saveFunction(*previousConfig.document, configPath) : previousConfig.document->saveFile(configPath))
                              : previousConfig.error;
    if (revertError) {
        removal.revertError = revertError->message;
    } else {
        removal.isConfigReverted = true;
    }
    return removal;
}

KeyState getAdhocDefault(TargetKind kind) {
    return {kind == TargetKind::Client, false, 100, true};
}

KeyStateLoadResult KeyStateDb::parse(std::string text, std::string sourceName) {
    hcl::ParseResult parsed = hcl::HclDocument::parse(std::move(text), sourceName);
    if (!parsed.isOk()) {
        return {std::nullopt, parsed.error->message};
    }
    KeyStateDb db(std::move(*parsed.document), sourceName);
    ConfigReader rootReader(sourceName, db.document_.getRoot(), "");
    for (const Block* block : db.document_.getRoot().getBlocks()) {
        if (block->type == "client") {
            if (auto error = checkOneLabel(sourceName, *block)) return {std::nullopt, error};
            const std::string& clientName = block->labels[0];
            if (db.clients_.count(clientName) > 0) {
                return {std::nullopt, formatConfigError(sourceName, block->line, "duplicate " + formatLabeled("client", clientName))};
            }
            const std::string context = formatLabeled("client", clientName);
            ConfigReader clientReader(sourceName, block->body, context);
            ClientEntries entries;
            for (const Block* keyBlock : block->body.getBlocks()) {
                if (keyBlock->type != "key") continue;
                if (auto error = readKeyBlock(sourceName, context, *keyBlock, entries)) return {std::nullopt, error};
            }
            if (auto error = clientReader.finish({"key"})) return {std::nullopt, error};
            db.clients_[clientName] = std::move(entries);
        } else if (block->type == "unknown") {
            if (auto error = checkOneLabel(sourceName, *block)) return {std::nullopt, error};
            const std::string clientId = toLowerAscii(block->labels[0]);
            if (db.unknownLabels_.count(clientId) > 0) {
                return {std::nullopt, formatConfigError(sourceName, block->line, "duplicate " + formatLabeled("unknown", clientId))};
            }
            UnknownClientState state;
            ConfigReader unknownReader(sourceName, block->body, formatLabeled("unknown", clientId));
            unknownReader.readString("firstSeen", state.firstSeen);
            unknownReader.readString("lastSeen", state.lastSeen);
            unknownReader.readString("link", state.link);
            unknownReader.readString("type", state.type);
            if (auto error = unknownReader.finish({})) return {std::nullopt, error};
            db.unknownLabels_[clientId] = block->labels[0];
            db.unknownClients_[clientId] = std::move(state);
        }
    }
    if (auto error = rootReader.finish({"client", "unknown"})) {
        return {std::nullopt, error};
    }
    return {std::move(db), std::nullopt};
}

KeyStateLoadResult KeyStateDb::loadFile(const std::string& path) {
    std::error_code statusError;
    const std::filesystem::file_status fileStatus = std::filesystem::status(hcl::getPathFromUtf8(path), statusError);
    const bool isMissing = fileStatus.type() == std::filesystem::file_type::not_found ||
                           statusError == std::errc::no_such_file_or_directory || statusError == std::errc::not_a_directory;
    if (isMissing) {
        return parse("", path);
    }
    if (statusError) {
        return {std::nullopt, path + ": " + statusError.message()};
    }
    hcl::ParseResult loadedDocument = hcl::HclDocument::loadFile(path);
    if (!loadedDocument.isOk()) {
        return {std::nullopt, loadedDocument.error->message};
    }
    return parse(loadedDocument.document->toString(), path);
}

std::vector<ClientKey> KeyStateDb::getKeys(const ServerSettings& settings, const std::string& clientName) const {
    std::vector<ClientKey> keys;
    const ClientEntry* client = settings.findClient(clientName);
    if (client == nullptr) {
        return keys;
    }
    const auto clientEntries = clients_.find(clientName);
    const ClientEntries noEntries;
    const ClientEntries& entries = clientEntries == clients_.end() ? noEntries : clientEntries->second;
    for (const KeyEntry& configKey : client->keys) {
        ClientKey key{configKey.target, *settings.findTargetKind(configKey.target), configKey.autoJoin, configKey.autoTalk,
                      100, false, configKey.autoJoin, configKey.autoTalk};
        const auto entry = findEntry(entries, configKey.target);
        if (entry != entries.end()) {
            const KeyState state = getResolvedState(settings, *client, configKey.target, entry->second);
            key.hear = state.hear;
            key.talk = state.talk;
            key.volume = state.volume;
        }
        keys.push_back(std::move(key));
    }
    for (const auto& [target, storedState] : entries) {
        if (isLiveAdhocEntry(settings, *client, target, storedState)) {
            const KeyState state = getResolvedState(settings, *client, target, storedState);
            keys.push_back({target, *settings.findTargetKind(target), state.hear, state.talk, state.volume, true, false, false});
        }
    }
    return keys;
}

std::optional<KeyState> KeyStateDb::findStoredState(const std::string& clientName, const std::string& target) const {
    const auto clientEntries = clients_.find(clientName);
    if (clientEntries == clients_.end()) {
        return std::nullopt;
    }
    const auto entry = findEntry(clientEntries->second, target);
    return entry == clientEntries->second.end() ? std::nullopt : std::optional<KeyState>(entry->second);
}

std::vector<std::string> KeyStateDb::getClientNames() const {
    std::vector<std::string> clientNames;
    for (const auto& [clientName, entries] : clients_) {
        if (!entries.empty()) clientNames.push_back(clientName);
    }
    return clientNames;
}

std::optional<KeyStateError> KeyStateDb::changeKey(const ServerSettings& settings, const std::string& clientName,
                                                   const std::string& target, bool isKeyRequired, const KeyChange& change,
                                                   Snapshot& nextSnapshot) const {
    using Kind = KeyStateError::Kind;
    const ClientEntry* client = settings.findClient(clientName);
    if (client == nullptr) return makeError(Kind::NotFound, "no client \"" + clientName + "\"");
    const std::optional<TargetKind> targetKind = settings.findTargetKind(target);
    if (!targetKind) return makeError(Kind::NotFound, "no group or client \"" + target + "\"");
    if (target == clientName) return makeError(Kind::InvalidArgument, "target is the client itself");
    ClientEntries& entries = nextSnapshot.clients[clientName];
    const auto entry = findEntry(entries, target);
    if (const KeyEntry* configKey = client->findKey(target)) {
        KeyState state = entry != entries.end() ? getResolvedState(settings, *client, target, entry->second)
                                                : KeyState{configKey->autoJoin, configKey->autoTalk, 100, false};
        state.isAdhoc = false;
        change(state);
        if (entry != entries.end()) {
            entry->second = state;
        } else {
            entries.emplace_back(target, state);
        }
        return std::nullopt;
    }
    const bool isLiveAdhoc = entry != entries.end() && isLiveAdhocEntry(settings, *client, target, entry->second);
    if (isKeyRequired && !isLiveAdhoc) return makeError(Kind::NotFound, "\"" + target + "\" is not a key");
    KeyState state = isLiveAdhoc ? getResolvedState(settings, *client, target, entry->second) : getAdhocDefault(*targetKind);
    change(state);
    if (hasAdhocDefault(state, *targetKind)) {
        if (entry != entries.end()) entries.erase(entry);
    } else if (isLiveAdhoc) {
        entry->second = state;
    } else {
        // A stale entry goes, the new adhoc key is last.
        if (entry != entries.end()) entries.erase(entry);
        entries.emplace_back(target, state);
    }
    return std::nullopt;
}

std::optional<KeyStateError> KeyStateDb::commitKeyChange(Snapshot nextSnapshot) {
    if (auto error = commit(std::move(nextSnapshot))) {
        return makeError(KeyStateError::Kind::WriteFailed, *error);
    }
    return std::nullopt;
}

std::optional<KeyStateError> KeyStateDb::setHear(const ServerSettings& settings, const std::string& clientName,
                                                 const std::string& target, bool isHearing) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    const auto change = [&](KeyState& state) { state.hear = isHearing; };
    if (auto error = changeKey(settings, clientName, target, false, change, nextSnapshot)) return error;
    return commitKeyChange(std::move(nextSnapshot));
}

std::optional<KeyStateError> KeyStateDb::setTalk(const ServerSettings& settings, const std::string& clientName,
                                                 const std::string& target, bool isTalking) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    const auto change = [&](KeyState& state) { state.talk = isTalking; };
    if (auto error = changeKey(settings, clientName, target, false, change, nextSnapshot)) return error;
    return commitKeyChange(std::move(nextSnapshot));
}

std::optional<KeyStateError> KeyStateDb::stopAllTalk(const ServerSettings& settings, const std::string& clientName) {
    hasAppliedLastWrite_ = false;
    if (settings.findClient(clientName) == nullptr) {
        return makeError(KeyStateError::Kind::NotFound, "no client \"" + clientName + "\"");
    }
    Snapshot nextSnapshot = getSnapshot();
    const auto change = [](KeyState& state) { state.talk = false; };
    for (const ClientKey& key : getKeys(settings, clientName)) {
        if (!key.talk) continue;
        if (auto error = changeKey(settings, clientName, key.target, false, change, nextSnapshot)) return error;
    }
    return commitKeyChange(std::move(nextSnapshot));
}

std::optional<KeyStateError> KeyStateDb::setVolume(const ServerSettings& settings, const std::string& clientName,
                                                   const std::string& target, int volumePercent) {
    hasAppliedLastWrite_ = false;
    if (volumePercent < 0 || volumePercent > kMaxVolumePercent) {
        return makeError(KeyStateError::Kind::InvalidArgument, "volume must be 0 to 200");
    }
    Snapshot nextSnapshot = getSnapshot();
    const auto change = [&](KeyState& state) { state.volume = volumePercent; };
    if (auto error = changeKey(settings, clientName, target, true, change, nextSnapshot)) return error;
    return commitKeyChange(std::move(nextSnapshot));
}

std::optional<KeyStateError> KeyStateDb::demoteKey(const ServerSettings& previousSettings, const std::string& clientName,
                                                   const std::string& target) {
    hasAppliedLastWrite_ = false;
    const ClientEntry* client = previousSettings.findClient(clientName);
    if (client == nullptr || client->findKey(target) == nullptr) {
        return makeError(KeyStateError::Kind::NotFound, "\"" + target + "\" is not a configured key");
    }
    const std::vector<ClientKey> keys = getKeys(previousSettings, clientName);
    const auto key = std::find_if(keys.begin(), keys.end(), [&](const ClientKey& clientKey) { return clientKey.target == target; });
    Snapshot nextSnapshot = getSnapshot();
    ClientEntries& entries = nextSnapshot.clients[clientName];
    const auto entry = findEntry(entries, target);
    if (entry != entries.end()) {
        entries.erase(entry);
    }
    const KeyState state{key->hear, key->talk, key->volume, true};
    if (!hasAdhocDefault(state, key->kind)) {
        entries.emplace_back(target, state);
    }
    return commitKeyChange(std::move(nextSnapshot));
}

std::optional<std::string> KeyStateDb::recordUnknownClient(const std::string& clientId, const std::string& link,
                                                           const std::string& type, StateTime now) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    UnknownClientState& state = nextSnapshot.unknownClients[toLowerAscii(clientId)];
    const std::string nowText = formatIsoUtc(now);
    if (state.firstSeen.empty()) {
        state.firstSeen = nowText;
    }
    state.lastSeen = nowText;
    state.link = link;
    state.type = type;
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> KeyStateDb::removeUnknownClient(const std::string& clientId) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    nextSnapshot.unknownClients.erase(toLowerAscii(clientId));
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> KeyStateDb::cleanUp(const ServerSettings& settings) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    for (auto clientEntries = nextSnapshot.clients.begin(); clientEntries != nextSnapshot.clients.end();) {
        const ClientEntry* client = settings.findClient(clientEntries->first);
        if (client == nullptr) {
            clientEntries = nextSnapshot.clients.erase(clientEntries);
            continue;
        }
        ClientEntries& entries = clientEntries->second;
        std::erase_if(entries, [&](std::pair<std::string, KeyState>& entry) {
            if (client->findKey(entry.first) != nullptr) {
                entry.second.isAdhoc = false;
                return false;
            }
            if (!isLiveAdhocEntry(settings, *client, entry.first, entry.second)) {
                return true;
            }
            return hasAdhocDefault(getResolvedState(settings, *client, entry.first, entry.second),
                                   *settings.findTargetKind(entry.first));
        });
        ++clientEntries;
    }
    std::erase_if(nextSnapshot.unknownClients,
                  [&](const auto& unknownEntry) { return settings.findClientById(unknownEntry.first) != nullptr; });
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> KeyStateDb::commit(Snapshot nextSnapshot) {
    hasAppliedLastWrite_ = false;
    std::erase_if(nextSnapshot.clients, [](const auto& clientEntries) { return clientEntries.second.empty(); });
    hcl::HclDocument nextDocument = document_;
    std::map<std::string, std::string> nextUnknownLabels = unknownLabels_;
    bool isChanged = false;

    for (const auto& [clientName, entries] : clients_) {
        if (nextSnapshot.clients.count(clientName) == 0) {
            if (auto error = toError(nextDocument.removeBlock({{"client", {clientName}}}))) return error;
            isChanged = true;
        }
    }
    for (const auto& [clientName, nextEntries] : nextSnapshot.clients) {
        const BlockPath clientPath{{"client", {clientName}}};
        const auto previousClient = clients_.find(clientName);
        if (previousClient == clients_.end()) {
            if (auto error = toError(nextDocument.addBlock({}, "client", {clientName}))) return error;
            isChanged = true;
        }
        const ClientEntries noEntries;
        const ClientEntries& previousEntries = previousClient == clients_.end() ? noEntries : previousClient->second;
        if (auto error = writeClientEntries(nextDocument, clientPath, previousEntries, nextEntries, isChanged)) return error;
    }
    for (const auto& [clientId, state] : unknownClients_) {
        if (nextSnapshot.unknownClients.count(clientId) == 0) {
            if (auto error = toError(nextDocument.removeBlock({{"unknown", {getLabel(unknownLabels_, clientId)}}}))) return error;
            nextUnknownLabels.erase(clientId);
            isChanged = true;
        }
    }
    for (const auto& [clientId, nextState] : nextSnapshot.unknownClients) {
        const auto previousEntry = unknownClients_.find(clientId);
        const bool isNew = previousEntry == unknownClients_.end();
        if (!isNew && previousEntry->second == nextState) {
            continue;
        }
        if (isNew) {
            nextUnknownLabels[clientId] = clientId;
            if (auto error = toError(nextDocument.addBlock({}, "unknown", {clientId}))) return error;
        }
        const BlockPath unknownPath{{"unknown", {getLabel(nextUnknownLabels, clientId)}}};
        if (auto error = writeUnknown(nextDocument, unknownPath, nextState, isNew ? nullptr : &previousEntry->second)) return error;
        isChanged = true;
    }

    if (!isChanged) {
        return std::nullopt;
    }
    const std::optional<hcl::HclError> saveError = saveFunction_(nextDocument, path_);
    if (saveError && !saveError->isFileReplaced) {
        return saveError->message;
    }
    document_ = std::move(nextDocument);
    clients_ = std::move(nextSnapshot.clients);
    unknownClients_ = std::move(nextSnapshot.unknownClients);
    unknownLabels_ = std::move(nextUnknownLabels);
    hasAppliedLastWrite_ = true;
    return toError(saveError);
}

std::string describeKeyStateDb(const KeyStateDb& db) {
    std::ostringstream text;
    const std::vector<std::string> clientNames = db.getClientNames();
    text << "state: " << clientNames.size() << " clients, " << db.getUnknownClients().size() << " unknown\n";
    for (const std::string& clientName : clientNames) {
        text << "  client " << clientName << "\n";
    }
    for (const auto& [clientId, state] : db.getUnknownClients()) {
        text << "  unknown " << clientId << ": link " << state.link << ", type " << state.type << ", last seen "
             << state.lastSeen << "\n";
    }
    return text.str();
}

} // namespace v2
