// Domain: federation
// @spec federation-mesh — 
#include "federation/alerts.hpp"

#include "common/json_fields.hpp"
#include "federation/peer_states.hpp"
#include "process/process_log.hpp"

#include <algorithm>
#include <set>

namespace excubitor::federation {
namespace {

std::string duration(long long ms) {
    const long long minutes = ms / 60'000;
    if (minutes < 60) return std::to_string(std::max(1LL, minutes)) + " 分";
    return std::to_string(minutes / 60) + " 時間 " + std::to_string(minutes % 60) + " 分";
}

std::string label(const std::string& key) {
    if (key == "memory") return "メモリ";
    if (key == "cpu") return "CPU";
    return key.starts_with("disk:") ? "ストレージ " + key.substr(5) : key;
}

std::string state_line(const AlertObservation& seen) {
    return "状態: " + seen.status + (seen.error && !seen.error->empty() ? " — " + *seen.error : "");
}

} // namespace

void AlertNotifier::notify(const std::vector<AlertObservation>& observations, long long now_ms, long long down_after_ms, const Send& send) {
    std::set<std::string> seen_ids;
    for (const auto& seen : observations) seen_ids.insert(seen.id);
    std::erase_if(states_, [&seen_ids](const auto& entry) { return !seen_ids.contains(entry.first); });
    for (const auto& seen : observations) {
        if (seen.status == "pending") continue;
        State& state = states_[seen.id];
        if (seen.status == "unauthorized" || seen.status == "unregistered" || is_local_monitoring_block(seen.error)) {
            blocked(seen, state, send);
        } else if (seen.status == "up") {
            recovered(seen, state, now_ms, send);
            resources(seen, state, send);
        } else {
            unreachable(seen, state, now_ms, down_after_ms, send);
        }
    }
}

void AlertNotifier::blocked(const AlertObservation& seen, State& state, const Send& send) {
    if (!state.blocked_told) {
        send("⚠️ **拠点の監視を確認できません: " + seen.node + "**\n認証・登録の設定を確認してください。拠点が停止したことを示す通知ではありません。\n" + state_line(seen));
        state.blocked_told = true;
    }
    // Time without authentication is no downtime, and its end no recovery.
    state.down_since.reset();
    state.down_told = false;
}

void AlertNotifier::unreachable(const AlertObservation& seen, State& state, long long now_ms, long long down_after_ms, const Send& send) {
    if (!state.down_since) state.down_since = now_ms;
    const long long silent = now_ms - *state.down_since;
    if (state.down_told || silent < down_after_ms) return;
    send("🚨 **拠点が応答しません: " + seen.node + "**\n" + duration(silent) + " 応答なし (" + process::iso_time(*state.down_since) + " から)。\n" + state_line(seen));
    state.down_told = true;
}

void AlertNotifier::recovered(const AlertObservation& seen, State& state, long long now_ms, const Send& send) {
    if (state.blocked_told) {
        send("✅ **拠点の監視を再開: " + seen.node + "** (認証済みの応答を確認)");
        state.blocked_told = false;
    }
    if (state.down_since && state.down_told) {
        send("✅ **拠点が応答を再開: " + seen.node + "** (応答なし " + duration(now_ms - *state.down_since) + ")");
    }
    state.down_since.reset();
    state.down_told = false;
}

void AlertNotifier::resources(const AlertObservation& seen, State& state, const Send& send) {
    if (!seen.alerts.is_array()) return;
    std::set<std::string> current;
    std::string raised;
    for (const Json& alert : seen.alerts) {
        const std::string key = fields::text_or_empty(alert, "key");
        current.insert(key);
        const auto told = state.told.find(key);
        const bool worse = told != state.told.end() && told->second == "warn" && alert["level"] == "critical";
        if (told == state.told.end() || worse) raised += "\n- [" + fields::text_or_empty(alert, "level") + "] " + fields::text_or_empty(alert, "message");
    }
    if (!raised.empty()) send("⚠️ **拠点の資源アラート: " + seen.node + "**" + raised);
    // Told, or told as critical and only a warning now: a later critical is told again.
    for (const Json& alert : seen.alerts) {
        const std::string key = fields::text_or_empty(alert, "key");
        if (!state.told.contains(key)) state.order.push_back(key);
        state.told[key] = fields::text_or_empty(alert, "level");
    }
    std::string resolved;
    for (const auto& key : state.order) {
        if (!current.contains(key)) resolved += (resolved.empty() ? "" : ", ") + label(key);
    }
    if (resolved.empty()) return;
    send("✅ **資源アラート解消: " + seen.node + "** (" + resolved + ")");
    std::erase_if(state.told, [&current](const auto& entry) { return !current.contains(entry.first); });
    std::erase_if(state.order, [&current](const auto& key) { return !current.contains(key); });
}

} // namespace excubitor::federation
