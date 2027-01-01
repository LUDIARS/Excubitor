// Domain: federation
// The requests this node took (src/federation/operations/store.ts), in federation_operations:
//   queued -> running -> succeeded / failed
//   running -> restarting (Excubitor restarts itself) -> succeeded / failed after the restart
// A row keeps the steps done so far, so the site that asked can follow them.
#pragma once

#include "db/shared_database.hpp"
#include "operations/request.hpp"
#include "update/steps.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::operations {

using update::StepResult;

/** In `meta`: it was asked for as a chain, which does not outlive the process. */
inline constexpr const char* kChainMeta = "chain";

struct Record {
    std::string id;
    std::string requested_by;
    /** The registered peer that asked; unset: this node's own screen. */
    std::optional<std::string> requester_peer_id;
    Target target;
    std::string action;
    /** Where an update comes from: origin or mesh. */
    std::string source;
    std::string status;
    std::optional<std::string> error;
    /** [{"step", "ok", "detail"}] */
    Json steps = Json::array();
    Json meta = Json::object();
    long long created_at = 0;
    std::optional<long long> started_at;
    std::optional<long long> finished_at;

    /** toSummary: what the screens and the other site see (never `meta`). */
    [[nodiscard]] Json summary() const;
    /** The summary and the steps. */
    [[nodiscard]] Json detail() const;
};

struct NewOperation {
    std::string id;
    std::string requested_by;
    std::optional<std::string> requester_peer_id;
    Target target;
    std::string action;
    std::string source;
    Json meta = Json::object();
    long long now_ms = 0;
};

/** Safe for several threads. */
class OperationStore {
public:
    explicit OperationStore(db::SharedDatabase& database) : database_(database) {}

    Record create(const NewOperation& given);
    std::optional<Record> get(const std::string& id);
    /** Newest first. */
    std::vector<Record> recent(int limit);
    /** Oldest first. */
    std::vector<Record> with_status(const std::string& status);
    void mark_running(const std::string& id, long long now_ms);
    void append_step(const std::string& id, const StepResult& step);
    void set_meta(const std::string& id, const Json& meta);
    /** `meta` replaces what the row had. */
    void mark_restarting(const std::string& id, const Json& meta);
    /** `error` unset: succeeded. */
    void finish(const std::string& id, const std::optional<std::string>& error, long long now_ms);

private:
    db::SharedDatabase& database_;
};

} // namespace excubitor::operations
