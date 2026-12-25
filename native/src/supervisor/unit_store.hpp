// Domain: local-control
// @spec サービスの操作の単位 / 読み直し
// data/local-control-units.json: the last operations told unit by unit, so that the same operation_id is done once and can
// be read again after the backend or the supervisor restarted. It is a file of its own: a supervisor from before the units
// refuses a state file (state_store.hpp) with an answer it does not know, and would not start after a step back.
#pragma once

#include <lapilli/json.hpp>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

struct UnitRecord {
    std::string operation_id;
    /** "service:<code>" */
    std::string target_key;
    std::string action;
    /** "auto" or "never". */
    std::string build;
    std::string actor;
    long long accepted_at = 0;
    Json units = Json::array();
    /** The whole answer; null while it is under way. */
    Json response;

    [[nodiscard]] Json json() const;
    /** The same work was asked for. */
    [[nodiscard]] bool same_request(const UnitRecord& other) const;
};

/** Thread-safety: thread-safe (the lock is held while the file is written). Reentrancy: `persist` must not call back. */
class UnitStore {
public:
    /** `persist` replaces the file write (tests). */
    explicit UnitStore(std::filesystem::path path, std::function<void(const std::string&)> persist = {}, std::size_t max_operations = 100);

    /** Reads the file. What was under way ends with `interrupted`. A file that cannot be read counts as empty, and the reason is returned. */
    std::optional<std::string> initialize(long long now_ms, const std::function<Json(const UnitRecord&)>& interrupted);

    [[nodiscard]] std::optional<UnitRecord> get(const std::string& operation_id) const;
    /** Throws, and forgets the record again, when it cannot be written. */
    void accept(const UnitRecord& record);
    // The work was done: a write that fails is thrown, but the record keeps the news.
    void set_units(const std::string& operation_id, const Json& units);
    void complete(const std::string& operation_id, const Json& units, const Json& response);

private:
    UnitRecord* find(const std::string& operation_id);
    void write() const;

    std::filesystem::path path_;
    std::function<void(const std::string&)> persist_;
    std::size_t max_operations_;
    mutable std::mutex mutex_;
    std::vector<UnitRecord> records_;
};

} // namespace excubitor::supervisor
