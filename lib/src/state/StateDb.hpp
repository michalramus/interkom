#pragma once

#include "config/ServerConfigFile.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Mute, deaf and volume of one client in one group.
struct GroupState {
    bool mute = false;
    bool deaf = false;
    int volume = 100; // percent, 0..200

    bool operator==(const GroupState& other) const = default;
};

// A client that connected without being in the config.
struct UnknownClientState {
    std::string firstSeen; // ISO-8601 UTC
    std::string lastSeen;
    std::string link;
    std::string type;

    bool operator==(const UnknownClientState& other) const = default;
};

using StateTime = std::chrono::system_clock::time_point;

// `2026-12-28T20:15:00Z`.
std::string formatIsoUtc(StateTime time);

class StateDb;
struct StateLoadResult;

// The live state file. Every write is saved at once; if the save fails nothing changes.
// Not thread-safe: the owner serializes calls.
class StateDb {
public:
    // A missing file is an empty database; the file is created by the first write.
    static StateLoadResult loadFile(const std::string& path);
    static StateLoadResult parse(std::string text, std::string sourceName);

    // The stored state, or the defaults for a group without an entry.
    GroupState getGroupState(const std::string& clientId, const std::string& groupId) const;
    // Every group listed for the client.
    std::map<std::string, GroupState> getClientStates(const std::string& clientId) const;
    const std::map<std::string, UnknownClientState>& getUnknownClients() const { return unknownClients_; }
    // Ids of clients with at least one group entry.
    std::vector<std::string> getClientIds() const;

    // Without a group id, every group of memberGroupIds changes.
    std::optional<std::string> setMute(const std::string& clientId, const std::optional<std::string>& groupId, bool isMuted,
                                       const std::vector<std::string>& memberGroupIds);
    std::optional<std::string> setDeaf(const std::string& clientId, const std::optional<std::string>& groupId, bool isDeaf,
                                       const std::vector<std::string>& memberGroupIds);
    // Percent 0..200.
    std::optional<std::string> setVolume(const std::string& clientId, const std::string& groupId, int volumePercent);

    // Sets firstSeen on the first call; later calls update lastSeen, link and type.
    std::optional<std::string> recordUnknownClient(const std::string& clientId, const std::string& link,
                                                   const std::string& type, StateTime now);
    std::optional<std::string> removeUnknownClient(const std::string& clientId);

    // Whether the latest write changed the state, even if saving then reported an error.
    bool hasAppliedLastWrite() const { return hasAppliedLastWrite_; }

    // Replaces how the document is saved; for tests.
    using SaveFunction = std::function<std::optional<hcl::HclError>(const hcl::HclDocument&, const std::string&)>;
    void setSaveFunction(SaveFunction saveFunction) { saveFunction_ = std::move(saveFunction); }

    // Drops entries of clients and groups the config no longer has, and unknowns that are configured now.
    std::optional<std::string> cleanUp(const ServerSettings& settings);

private:
    StateDb(hcl::HclDocument document, std::string path) : document_(std::move(document)), path_(std::move(path)) {}

    using ClientGroups = std::map<std::string, GroupState>;
    struct Snapshot {
        std::map<std::string, ClientGroups> clients;
        std::map<std::string, UnknownClientState> unknownClients;
    };

    // Writes the differences to a copy of the document, saves it and then adopts the snapshot.
    // If the save fails after the file was replaced, the snapshot is adopted and the error is returned.
    std::optional<std::string> commit(Snapshot nextSnapshot);
    Snapshot getSnapshot() const { return {clients_, unknownClients_}; }
    std::optional<std::string> setGroupFlags(const std::string& clientId, const std::optional<std::string>& groupId,
                                             const std::vector<std::string>& memberGroupIds, bool GroupState::*flag,
                                             bool value);

    bool hasAppliedLastWrite_ = false;
    hcl::HclDocument document_;
    std::string path_;
    SaveFunction saveFunction_ = [](const hcl::HclDocument& document, const std::string& path) { return document.saveFile(path); };
    std::map<std::string, ClientGroups> clients_;
    std::map<std::string, UnknownClientState> unknownClients_;
    std::map<std::string, std::string> clientLabels_;  // id to the label as written in the file
    std::map<std::string, std::string> unknownLabels_;
};

struct StateLoadResult {
    std::optional<StateDb> db;
    std::optional<std::string> error; // `<file>:<line>: <message>`

    bool isOk() const { return db.has_value(); }
};

// A short multi-line summary of the stored state.
std::string describeStateDb(const StateDb& db);
