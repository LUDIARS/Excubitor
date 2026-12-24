// Domain: scanner
// @spec 18. v0.9 — 監視ループの軽量化と拠点メッシュ
#include "monitor/downtime.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::monitor {

using lapilli::Json;

Json DowntimeSummary::to_json() const {
    Json body = Json::object();
    body["window_ms"] = window_ms;
    body["downtime_ms"] = downtime_ms;
    body["uptime_ratio"] = fields::or_null(uptime_ratio);
    body["incidents"] = incidents;
    body["current_down_since"] = fields::or_null(current_down_since);
    body["current_down_ms"] = current_down_ms;
    body["last_probe_at"] = fields::or_null(last_probe_at);
    body["last_ok_at"] = fields::or_null(last_ok_at);
    body["last_down_at"] = fields::or_null(last_down_at);
    return body;
}

DowntimeSummary compute_downtime(std::vector<LivenessSample> samples, long long since, long long now, long long window_ms) {
    since = std::min(since, now);
    std::erase_if(samples, [now](const LivenessSample& sample) { return sample.t > now; });
    std::stable_sort(samples.begin(), samples.end(), [](const LivenessSample& a, const LivenessSample& b) { return a.t < b.t; });

    DowntimeSummary out;
    long long downtime = 0;
    std::optional<bool> state;
    long long cursor = since;
    std::optional<long long> down_since;
    for (const LivenessSample& sample : samples) {
        out.last_probe_at = sample.t;
        (sample.ok ? out.last_ok_at : out.last_down_at) = sample.t;
        if (sample.t < since) {
            state = sample.ok;
            if (!sample.ok) down_since = sample.t;
            continue;
        }
        if (state == std::optional<bool>(false)) downtime += std::max(0LL, sample.t - cursor);
        if (!sample.ok && state != std::optional<bool>(false)) {
            out.incidents += 1;
            down_since = sample.t;
        }
        if (sample.ok) down_since.reset();
        state = sample.ok;
        cursor = sample.t;
    }
    const bool down = state == std::optional<bool>(false);
    if (down) downtime += std::max(0LL, now - cursor);

    out.window_ms = std::max(0LL, window_ms);
    out.downtime_ms = std::clamp(downtime, 0LL, out.window_ms);
    if (out.window_ms > 0) {
        out.uptime_ratio = std::clamp(1.0 - static_cast<double>(out.downtime_ms) / static_cast<double>(out.window_ms), 0.0, 1.0);
    }
    if (down) {
        out.current_down_since = down_since ? down_since : out.last_down_at;
        out.current_down_ms = std::max(0LL, now - out.current_down_since.value_or(now));
    }
    return out;
}

std::map<std::string, DowntimeSummary> DowntimeReader::read(std::vector<std::string> codes, double window_min) {
    for (std::string& code : codes) code = lapilli::text::js_trim(code);
    std::erase_if(codes, [](const std::string& code) { return code.empty(); });
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    if (codes.empty()) return {};
    const long long now = now_ms_();
    const long long window_ms = std::max(60000LL, static_cast<long long>(std::floor(window_min * 60000)));
    const long long since = now - window_ms;

    constexpr long long kCacheMs = 5000;
    std::string key = std::to_string(window_ms);
    for (const std::string& code : codes) key += '\0' + code;
    {
        std::lock_guard lock(mutex_);
        const auto cached = cache_.find(key);
        if (cached != cache_.end() && now - cached->second.captured_at < kCacheMs) return cached->second.value;
    }

    // One statement whatever the number of codes: the list goes in as a JSON array.
    const auto rows = database_.with([&](db::Database& db) {
        return db.all(R"SQL(
            SELECT code, t, ok
            FROM (
              SELECT s.code AS code, lh.probed_at AS t, lh.ok AS ok, lh.id AS id
              FROM services s
              JOIN service_instances si ON si.service_id = s.id
              JOIN liveness_history lh ON lh.service_instance_id = si.id
              WHERE s.is_active = 1 AND s.code IN (SELECT value FROM json_each(?1)) AND lh.probed_at >= ?2
              UNION ALL
              SELECT s.code AS code, lh.probed_at AS t, lh.ok AS ok, lh.id AS id
              FROM services s
              JOIN liveness_history lh ON lh.id = (
                SELECT lh2.id
                FROM liveness_history lh2
                JOIN service_instances si2 ON si2.id = lh2.service_instance_id
                WHERE si2.service_id = s.id AND lh2.probed_at < ?2
                ORDER BY lh2.probed_at DESC, lh2.id DESC
                LIMIT 1
              )
              WHERE s.is_active = 1 AND s.code IN (SELECT value FROM json_each(?1))
            )
            ORDER BY code ASC, t ASC, id ASC
        )SQL", {lapilli::json::stringify(Json(codes)), since});
    });
    std::map<std::string, std::vector<LivenessSample>> samples;
    for (const auto& row : rows) {
        samples[db::as_text(row[0]).value_or("")].push_back({db::as_integer(row[1]).value_or(0), db::as_integer(row[2]).value_or(0) != 0});
    }
    std::map<std::string, DowntimeSummary> result;
    for (auto& [code, list] : samples) result[code] = compute_downtime(std::move(list), since, now, window_ms);

    std::lock_guard lock(mutex_);
    std::erase_if(cache_, [now](const auto& entry) { return now - entry.second.captured_at >= kCacheMs; });
    cache_[key] = {now, result};
    return result;
}

} // namespace excubitor::monitor
