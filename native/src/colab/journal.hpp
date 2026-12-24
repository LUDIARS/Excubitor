// Domain: compute
// @spec 実行と解放
// The Colab jobs of this site in data/excubitor.sqlite (src/colab/journal.ts, admission.ts): at most one that is not released,
// written down before anything is asked of Google. `state` is the Node version's JSON.
#pragma once

#include "colab/protocol.hpp"
#include "db/shared_database.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::colab {

/**
 * A job as it stands in the row: {id, fingerprint, request, cli: {cliPath, jobRoot, osUser}, program, phase, createdAt, deadlineAt,
 * endpoint, allocationAttempted, stopReason, outcome, files, events: [{at, phase}]}.
 */
struct Job {
    Json state;

    [[nodiscard]] std::string text(const char* key) const;
    [[nodiscard]] std::string id() const { return text("id"); }
    [[nodiscard]] std::string phase() const { return text("phase"); }
    /** Empty until the job has one. */
    [[nodiscard]] std::string outcome() const { return text("outcome"); }
    [[nodiscard]] std::string stop_reason() const { return text("stopReason"); }
    [[nodiscard]] std::string endpoint() const { return text("endpoint"); }
    [[nodiscard]] long long deadline() const { return state["deadlineAt"].get<long long>(); }
    /** <jobRoot>/<id> */
    [[nodiscard]] std::string folder() const;
    /** ex-<id>, its name at Google. */
    [[nodiscard]] std::string session() const { return "ex-" + id(); }
    /** colabReceipt: no path, no endpoint, no account. */
    [[nodiscard]] Json receipt() const;
};

/** colabFingerprint: two requests with one key are the same when this is. */
std::string fingerprint(const Json& request);

class Journal {
public:
    Journal(db::SharedDatabase& database, std::function<std::string()> new_id) : database_(database), new_id_(std::move(new_id)) {}

    std::optional<Job> get(const std::string& id) { return read("id = ?1", id); }
    std::optional<Job> active() { return read("active = 1 AND ?1 = ''", ""); }
    std::optional<Job> by_key(const std::string& key) { return read("idempotency_key = ?1", key); }

    struct Reservation {
        /** Unset: `conflict` (another request with this key) or busy. */
        std::optional<Job> job;
        bool created = false;
        bool conflict = false;
    };
    Reservation reserve(const Json& request, const Json& cli, const Json& program, long long now, long long deadline);
    /** Changes the named fields; a released job stays as it is. Throws when there is no such job. */
    Job update(const std::string& id, const Json& changes, long long now);

private:
    std::optional<Job> read(const char* where, const std::string& value);

    db::SharedDatabase& database_;
    std::function<std::string()> new_id_;
};

} // namespace excubitor::colab
