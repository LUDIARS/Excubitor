// Domain: http-api
#include "backend/observation_read.hpp"
#include <algorithm>
#include <cmath>

namespace excubitor::backend {
using lapilli::Json;
namespace {
template<class T> Json nullable(const std::optional<T>& value) { return value ? Json(*value) : Json(nullptr); }
} // namespace

Json cached_health(const scanner::Snapshot& snapshot, const std::string& code) {
    Json health{{"state","unknown"},{"reason",nullptr},{"detail",nullptr},{"checked_at",nullptr},{"reported_version",nullptr}};
    const auto it = snapshot.services.find(code);
    if (!snapshot.completed_at || it == snapshot.services.end()) return health;
    const auto& result = it->second;
    health["state"] = result.reason == "not_configured" ? "unmonitored" : (result.ok ? "up" : "down");
    health["reason"] = result.reason;
    health["detail"] = nullable(result.detail);
    health["checked_at"] = *snapshot.completed_at;
    health["reported_version"] = nullable(result.reported_version);
    return health;
}

Json recent_summaries(const log::Ring& ring, const log::Filter& filter, std::size_t limit) {
    Json logs = Json::array();
    for (const auto& entry : ring.recent(filter, std::clamp<std::size_t>(limit, 1, 5000))) {
        const char* level = nullptr;
        switch (entry.summary.level) {
            case log::Level::trace: level = "trace"; break;
            case log::Level::debug: level = "debug"; break;
            case log::Level::info: level = "info"; break;
            case log::Level::warn: level = "warn"; break;
            case log::Level::error: level = "error"; break;
            case log::Level::fatal: level = "fatal"; break;
            default: break;
        }
        logs.push_back(Json{{"id", entry.id}, {"code", entry.code}, {"channel", entry.channel == log::Channel::err ? "stderr" : "stdout"},
                            {"ts", entry.time_ms}, {"level", level ? Json(level) : Json(nullptr)}, {"line", "[redacted]"}});
    }
    return Json{{"logs", std::move(logs)}};
}

} // namespace excubitor::backend
