// Domain: federation
// The other Excubitor nodes this one knows (src/federation/store.ts, secret-box.ts): the remote_peers table.
// Tokens and Cloudflare Access secrets are sealed with the master key and leave this class only to sign or
// authenticate a request. Screens use the metadata query.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"

#include <lapilli/json.hpp>

#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::federation {

using lapilli::Json;

struct RemotePeer {
    std::string id;
    std::string name;
    std::string base_url;
    /** Empty when the stored value cannot be opened. */
    std::string token;
    std::optional<std::string> cf_access_id;
    std::optional<std::string> cf_access_secret;
    bool enabled = false;
    std::optional<long long> last_ok_at;
    std::optional<std::string> last_error;
    long long created_at = 0;
    long long updated_at = 0;

    // Stored credential fields used only to condition monitoring writes.
    std::vector<db::Value> stored_credentials;

    /** View of non-credential metadata. */
    [[nodiscard]] Json view() const;
};

struct PeerIdentity {
    std::string id;
    std::string name;
};

/** What a request changes; unset fields stay. An empty cf_access_secret removes it. */
struct PeerPatch {
    std::optional<std::string> name;
    std::optional<std::string> base_url;
    std::optional<std::string> token;
    std::optional<std::string> cf_access_id;
    std::optional<std::string> cf_access_secret;
    std::optional<bool> enabled;
};

/** Another peer has this address already: one node would be asked, and shown, twice. */
class PeerExists : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/**
 * Safe for several threads.
 * Thread-safety: thread-safe (mutex_ guards the copies, SharedDatabase the rows). Reentrancy: calls nothing back.
 */
class PeerStore {
public:
    PeerStore(db::SharedDatabase& database, const env::Reader& env);

    std::vector<RemotePeer> list();
    std::vector<RemotePeer> monitoring_metadata();
    std::optional<RemotePeer> monitoring_credentials(const RemotePeer& expected);
    bool mark_monitoring_result(const RemotePeer& peer, bool ok, const std::optional<std::string>& error);
    std::optional<RemotePeer> get(const std::string& id);
    /** The enabled ones, without opening a secret. */
    std::vector<PeerIdentity> enabled();
    /** cachedAuthenticationPeers: the last list() or change, so that authenticating reads no database. */
    std::vector<RemotePeer> cached() const;

    /** `given` has a name, an address and a token. Throws PeerExists. */
    RemotePeer create(const std::string& id, const PeerPatch& given);
    /** nullopt when there is no such peer. Throws PeerExists when the new address is another peer's. */
    std::optional<RemotePeer> update(const std::string& id, const PeerPatch& patch);
    bool remove(const std::string& id);
    void mark_result(const std::string& id, bool ok, const std::optional<std::string>& error);

    struct Resealed {
        int resealed = 0;
        int failed = 0;
    };
    /** resealLegacyPeerSecrets: values sealed with the old guessable key, or never sealed, are sealed with the stored one. */
    Resealed reseal_legacy();

private:
    struct Opened {
        std::optional<std::string> value;
        bool needs_reseal = false;
    };
    [[nodiscard]] Opened open_secret(const std::string& stored) const;
    /** open_secret, remembered: deriving the key takes tens of milliseconds and the same text opens the same way. */
    std::optional<std::string> opened(const std::optional<std::string>& stored);
    [[nodiscard]] std::string seal_secret(const std::string& value) const;
    RemotePeer peer_of(const Json& row, bool credentials = true);

    db::SharedDatabase& database_;
    const env::Reader& env_;
    mutable std::mutex mutex_;
    std::map<std::string, std::optional<std::string>> opened_;
    std::list<std::string> opened_order_;
    std::vector<RemotePeer> cached_;
};

} // namespace excubitor::federation
