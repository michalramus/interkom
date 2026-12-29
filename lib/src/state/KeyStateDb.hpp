#pragma once

#include "config/ServerConfigV2.hpp"
#include "state/IsoTime.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// state.hcl of protocol v2: per client per key hear, talk, volume and adhoc.
namespace v2 {

// Hear, talk and volume of one key.
struct KeyState {
    bool hear = false;
    bool talk = false;
    int volume = 100; // percent, 0..200
    bool isAdhoc = false;
    bool hasHear = true; // false while the file has no hear attribute; the key's start value applies
    bool hasTalk = true;

    bool operator==(const KeyState& other) const = default;
};

// One key of a client as the protocol shows it (docs/protocol/commands.md, key state).
struct ClientKey {
    std::string target;
    TargetKind kind = TargetKind::Group;
    bool hear = false;
    bool talk = false;
    int volume = 100;
    bool isAdhoc = false;
    bool autoJoin = false; // false for adhoc keys
    bool autoTalk = false;

    bool operator==(const ClientKey& other) const = default;
};

// A client that connected without being in the config.
struct UnknownClientState {
    std::string firstSeen; // ISO-8601 UTC
    std::string lastSeen;
    std::string link;
    std::string type;

    bool operator==(const UnknownClientState& other) const = default;
};

// Why a key state change was refused or not saved.
struct KeyStateError {
    enum class Kind { NotFound, InvalidArgument, WriteFailed };
    Kind kind = Kind::NotFound;
    std::string message;
};

struct KeyStateLoadResult;
class KeyStateDb;

// Outcome of removing a configured key together with its state.
struct KeyRemoval {
    KeyEditResult configEdit;
    std::optional<KeyStateError> stateError; // the demote failed after the config was edited
    bool isConfigReverted = false;            // the config edit was undone after the demote failed
    std::optional<std::string> revertError;   // undoing the config edit failed too
};

// Removes the client's key from the config file first, then demotes it in the state with the settings from before the edit.
// If the config edit fails, the state is not touched; if the demote fails, the previous config is saved back.
KeyRemoval removeConfigKeyKeepingState(KeyStateDb& db, const std::string& configPath, const std::string& clientName,
                                       const std::string& target, const DocumentSaveFunction& saveFunction = {});

// The live state file. Every write is saved at once; if the save fails nothing changes.
// Not thread-safe: the owner serializes calls.
class KeyStateDb {
public:
    // A missing file is an empty database; the file is created by the first write.
    static KeyStateLoadResult loadFile(const std::string& path);
    static KeyStateLoadResult parse(std::string text, std::string sourceName);

    // Configured keys in config order, then adhoc keys in the order they were created; empty for an unknown name.
    std::vector<ClientKey> getKeys(const ServerSettings& settings, const std::string& clientName) const;
    // The stored entry of a target, if any, as written in the file.
    std::optional<KeyState> findStoredState(const std::string& clientName, const std::string& target) const;
    const std::map<std::string, UnknownClientState>& getUnknownClients() const { return unknownClients_; }
    // Names of clients with at least one entry.
    std::vector<std::string> getClientNames() const;

    // A target that is no key becomes an adhoc key; an adhoc key equal to its default is removed.
    std::optional<KeyStateError> setHear(const ServerSettings& settings, const std::string& clientName,
                                         const std::string& target, bool isHearing);
    std::optional<KeyStateError> setTalk(const ServerSettings& settings, const std::string& clientName,
                                         const std::string& target, bool isTalking);
    // Talk off on every key of the client.
    std::optional<KeyStateError> stopAllTalk(const ServerSettings& settings, const std::string& clientName);
    // Percent 0..200; only on an existing key.
    std::optional<KeyStateError> setVolume(const ServerSettings& settings, const std::string& clientName,
                                           const std::string& target, int volumePercent);
    // After a configured key was removed from the config, with the settings from before: keeps its state as a new adhoc key unless it equals the adhoc default.
    std::optional<KeyStateError> demoteKey(const ServerSettings& previousSettings, const std::string& clientName,
                                           const std::string& target);

    // Sets firstSeen on the first call; later calls update lastSeen, link and type.
    std::optional<std::string> recordUnknownClient(const std::string& clientId, const std::string& link,
                                                   const std::string& type, StateTime now);
    std::optional<std::string> removeUnknownClient(const std::string& clientId);

    // Drops clients and targets the config no longer has, entries of removed configured keys,
    // and unknowns that are configured now; an adhoc entry of a now configured key becomes a configured entry.
    std::optional<std::string> cleanUp(const ServerSettings& settings);

    // Whether the latest write changed the state, even if saving then reported an error.
    bool hasAppliedLastWrite() const { return hasAppliedLastWrite_; }

    // Replaces how the document is saved; for tests.
    void setSaveFunction(DocumentSaveFunction saveFunction) { saveFunction_ = std::move(saveFunction); }

private:
    KeyStateDb(hcl::HclDocument document, std::string path) : document_(std::move(document)), path_(std::move(path)) {}

    // Entries of one client in file order.
    using ClientEntries = std::vector<std::pair<std::string, KeyState>>;
    struct Snapshot {
        std::map<std::string, ClientEntries> clients;
        std::map<std::string, UnknownClientState> unknownClients;
    };
    // A state change of one key.
    using KeyChange = std::function<void(KeyState&)>;

    // Writes the differences to a copy of the document, saves it and then adopts the snapshot.
    // If the save fails after the file was replaced, the snapshot is adopted and the error is returned.
    std::optional<std::string> commit(Snapshot nextSnapshot);
    Snapshot getSnapshot() const { return {clients_, unknownClients_}; }
    // Applies the change to the target's effective state in the snapshot.
    std::optional<KeyStateError> changeKey(const ServerSettings& settings, const std::string& clientName,
                                           const std::string& target, bool isKeyRequired, const KeyChange& change,
                                           Snapshot& nextSnapshot) const;
    std::optional<KeyStateError> commitKeyChange(Snapshot nextSnapshot);

    bool hasAppliedLastWrite_ = false;
    hcl::HclDocument document_;
    std::string path_;
    DocumentSaveFunction saveFunction_ = [](const hcl::HclDocument& document, const std::string& path) {
        return document.saveFile(path);
    };
    std::map<std::string, ClientEntries> clients_;
    std::map<std::string, UnknownClientState> unknownClients_;
    std::map<std::string, std::string> unknownLabels_; // id to the label as written in the file
};

struct KeyStateLoadResult {
    std::optional<KeyStateDb> db;
    std::optional<std::string> error; // `<file>:<line>: <message>`

    bool isOk() const { return db.has_value(); }
};

// The start state of an adhoc key: hear 0, talk 0 for a group; hear 1, talk 0 for a client.
KeyState getAdhocDefault(TargetKind kind);

// A short multi-line summary of the stored state.
std::string describeKeyStateDb(const KeyStateDb& db);

} // namespace v2
