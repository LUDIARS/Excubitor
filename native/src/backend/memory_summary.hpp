// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"
#include <lapilli/json.hpp>
#include <mutex>
#include "memory/summary_catalog.hpp"

namespace excubitor::backend {
// Keep only the names, runtime choices and thresholds needed by this reader.
class MemorySummary {
public:
    MemorySummary() = default;
    explicit MemorySummary(std::shared_ptr<const memory::SummaryCatalog> owner) : owner_(std::move(owner)) {
        if (!owner_) throw std::invalid_argument("missing summary owner");
    }
    // Internal only. nullopt means unavailable or expired, never an all-clear.
    std::optional<lapilli::Json> evaluate_history(const std::string& database, std::int64_t now_ms) const;
    bool supervised() const { return static_cast<bool>(owner_); }
    void publish(const lapilli::Json& catalog);
    std::optional<LocalResponse> read(const std::string& database, bool standalone) const;
private:
    const std::shared_ptr<const memory::SummaryCatalog> owner_;
    mutable std::mutex mutex_;
    std::shared_ptr<const lapilli::Json> settings_;
};
} // namespace excubitor::backend
