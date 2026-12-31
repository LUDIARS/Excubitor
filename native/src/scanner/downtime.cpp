// Domain: scanner
#include "scanner/downtime.hpp"
#include <lapilli/text.hpp>
#include <algorithm>
#include <set>

namespace excubitor::scanner {

std::map<std::string, Downtime> read_downtime(db::Database& database, const std::vector<std::string>& codes,
                                             std::int64_t now, std::int64_t window_ms) {
    if (now < 0) throw std::invalid_argument("expected epoch milliseconds");
    window_ms = std::max<std::int64_t>(60000, window_ms);
    const auto since = now - window_ms;
    std::set<std::string> unique;
    for (const auto& code : codes) {
        const auto key = lapilli::text::js_trim(code);
        if (!key.empty()) unique.insert(key);
    }
    if (unique.empty()) return {};
    std::vector<db::Value> params{since, now};
    std::string slots;
    for (const auto& key : unique) {
        if (!slots.empty()) slots += ",";
        params.emplace_back(key);
        slots += "?" + std::to_string(params.size());
    }
    const auto rows = database.all(
        "WITH active AS (SELECT id,code FROM services WHERE is_active=1 AND code IN (" + slots + ")) "
        "SELECT s.code,h.probed_at,h.ok,h.id FROM active s "
        "JOIN service_instances i ON i.service_id=s.id JOIN liveness_history h ON h.service_instance_id=i.id "
        "WHERE h.probed_at BETWEEN ?1 AND ?2 "
        "UNION ALL SELECT s.code,h.probed_at,h.ok,h.id FROM active s JOIN liveness_history h ON h.id=("
        "SELECT l.id FROM service_instances i JOIN liveness_history l ON l.service_instance_id=i.id "
        "WHERE i.service_id=s.id AND l.probed_at<?1 ORDER BY l.probed_at DESC,l.id DESC LIMIT 1) "
        "ORDER BY 1,2,4", params);
    std::map<std::string, Downtime> summaries;
    for (const auto& row : rows) {
        auto& summary = summaries[db::as_text(row[0]).value()];
        const auto time = db::as_integer(row[1]).value();
        const bool ok = db::as_integer(row[2]).value() != 0;
        if (summary.current_down_since)
            summary.downtime_ms += time - std::max(since, *summary.last_probe_at);
        if (ok) {
            summary.last_ok_at = time;
            summary.current_down_since.reset();
        } else {
            summary.last_down_at = time;
            if (!summary.current_down_since) {
                summary.current_down_since = time;
                if (time >= since) ++summary.incidents;
            }
        }
        summary.last_probe_at = time;
    }
    for (auto& [code, summary] : summaries) {
        summary.window_ms = window_ms;
        if (summary.current_down_since) {
            summary.downtime_ms += now - std::max(since, *summary.last_probe_at);
            summary.current_down_ms = now - *summary.current_down_since;
        }
        summary.uptime_ratio = 1.0 - static_cast<double>(summary.downtime_ms) / static_cast<double>(window_ms);
    }
    return summaries;
}

} // namespace excubitor::scanner
