// Domain: local-control
// state-store.ts: data/local-control-state.json, the supervisor's record of recent operations
// (for operation_id replay) and the last Excubitor backend status. Writes are serialised and
// atomic (temporary file + rename). A failed write of an acceptance is rolled back (nothing has
// happened yet, so the client may retry); a failed write of a completion or a backend status is
// kept in memory (the side effect already happened) and the error is rethrown.
#pragma once

#include "lapilli/json.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::supervisor {

using lapilli::Json;

/** The state file exists but is not what PersistedStateSchema accepts. */
class StateFileError : public std::runtime_error {
public:
    explicit StateFileError(const std::string& message) : std::runtime_error(message) {}
};

struct OperationRecord {
    std::string operation_id;
    std::string target_key;
    std::string action;
    std::string actor;
    std::string dispatch;
    Json response;
};

struct StateStoreOptions {
    std::size_t max_operations = 100;
    /** Replaces the file write (tests). Receives the whole state. */
    std::function<void(const Json&)> persist;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: StateStoreOptions is called with the lock held and must not call back. */
class StateStore {
public:
    explicit StateStore(std::filesystem::path path, StateStoreOptions options = {});

    /**
     * Reads the existing file (StateFileError when it is invalid), turns operations still
     * "accepted" into INTERRUPTED failures, keeps the last max_operations and writes it back.
     */
    void initialize(long long pid, const std::string& started_at);

    [[nodiscard]] std::optional<OperationRecord> get_operation(const std::string& operation_id) const;

    void record_accepted(const std::string& operation_id, const std::string& target_key, const std::string& action,
                         const std::string& accepted_at, const Json& response, const std::string& actor,
                         const std::string& dispatch);
    void record_completed(const std::string& operation_id, const std::string& completed_at, const Json& response);
    void record_excubitor(const Json& status);
    [[nodiscard]] std::optional<Json> excubitor_status() const;

    /** The current state (as it would be written). */
    [[nodiscard]] Json snapshot() const;

private:
    void update(const std::function<void(Json&)>& mutate, bool commit_on_persist_failure);
    void persist_now(const Json& state) const;
    [[nodiscard]] std::optional<Json> read_existing() const;
    [[nodiscard]] const Json& require_state() const;

    std::filesystem::path path_;
    StateStoreOptions options_;
    mutable std::mutex mutex_;
    std::optional<Json> state_;
};

/** PersistedStateSchema.parse(JSON.parse(text)): the state in schema order. Throws StateFileError. */
Json parse_persisted_state(std::string_view text);

} // namespace excubitor::supervisor
