// Domain: intrusion
#include "security_defense/report.hpp"

#include "common/json_fields.hpp"
#include "process/process_log.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <iterator>
#include <set>
#include <vector>

namespace excubitor::security_defense {
namespace {

using fields::text;
using fields::text_or_empty;
using lapilli::text::js_join;
using lapilli::text::js_slice;

std::string number_text(const Json& row, const char* key) { return lapilli::json::number_to_js_string(fields::number(row, key).value_or(0)); }

/** The first `most` rows that are wanted, each as a text. */
std::vector<std::string> texts_of(const Json& rows, std::size_t most, const std::function<bool(const Json&)>& wanted,
                                  const std::function<std::string(const Json&)>& written) {
    std::vector<std::string> out;
    for (const Json& row : rows) {
        if (out.size() < most && wanted(row)) out.push_back(written(row));
    }
    return out;
}
bool any(const Json&) { return true; }

std::string or_else(const std::string& given, const char* fallback) { return given.empty() ? fallback : given; }

/** The four largest numbers whose name starts like that. */
std::string top(const Json& metrics, const std::string& prefix) {
    const auto rows = texts_of(metrics, 4, [&prefix](const Json& row) { return text_or_empty(row, "name").starts_with(prefix); },
                               [&prefix](const Json& row) { return text_or_empty(row, "name").substr(prefix.size()) + "=" + number_text(row, "value"); });
    return or_else(js_join(rows, ", "), "記録なし");
}

std::string metric(const Json& metrics, const std::string& name) {
    for (const Json& row : metrics) {
        if (text_or_empty(row, "name") == name) return number_text(row, "value");
    }
    return "0";
}

/** networkEvidenceSummary */
std::string summary(const Json& row) {
    std::vector<std::string> owners;
    for (const Json& owner : fields::list(row, "owners")) owners.push_back(text(owner, "name").value_or("不明") + "(PID " + number_text(owner, "pid") + ")");
    std::vector<std::string> ports;
    for (const Json& port : fields::list(row, "ports")) ports.push_back(lapilli::json::number_to_js_string(port.get<double>()));
    const auto words = [&row](const char* key) { return js_join(fields::list(row, key).get<std::vector<std::string>>(), ","); };
    const std::string whole = text_or_empty(row, "ip") + " / " + process::iso_time(static_cast<long long>(fields::number(row, "lastAt").value_or(0))) + " / port " +
                              js_join(ports, ",") + " / " + words("reasons") + " / process " + or_else(js_join(owners, ", "), "不明") + " / domain " +
                              or_else(words("domains"), "未観測");
    return lapilli::text::js_length(whole) <= 300 ? whole : js_slice(whole, 0, 285) + "…（詳細はAPI）";
}

long long total(const Json& counts, const std::function<bool(const Json&)>& wanted) {
    long long sum = 0;
    for (const Json& row : counts) {
        if (wanted(row)) sum += static_cast<long long>(fields::number(row, "count").value_or(0));
    }
    return sum;
}

} // namespace

std::string daily_message(const std::string& site, const Json& data) {
    const Json& counts = fields::list(data, "counts");
    const Json& findings = fields::list(data, "findings");
    const Json& coverage = fields::list(data, "coverage");
    const Json& metrics = fields::list(data, "metrics");
    const auto is_network = [](const Json& row) { return text_or_empty(row, "rule").starts_with("network_"); };
    const auto is_healthy = [](const Json& row) { return text_or_empty(row, "state") == "healthy"; };
    Json destinations = Json::array();
    std::set<std::string> seen;
    for (const Json& row : fields::list(data, "network")) {
        if (seen.insert(text_or_empty(row, "ip")).second) destinations.push_back(row);
    }
    const auto unexplained = std::count_if(findings.begin(), findings.end(), [&](const Json& row) { return is_network(row) && !seen.contains(text_or_empty(row, "asset")); });
    const std::string day = text_or_empty(data, "day");
    const std::string http = js_join(texts_of(counts, 4, any,
                                              [](const Json& row) {
                                                  return text_or_empty(row, "service") + ":" + text_or_empty(row, "reason") + "/" + number_text(row, "status") + "=" +
                                                         number_text(row, "count");
                                              }),
                                     ", ");
    const std::string found = js_join(texts_of(findings, 5, [&](const Json& row) { return !is_network(row); },
                                               [](const Json& row) { return text_or_empty(row, "rule") + "=" + number_text(row, "count"); }),
                                      ", ");
    const std::string watched = js_join(texts_of(coverage, coverage.size(), is_healthy,
                                                 [](const Json& row) { return text_or_empty(row, "source") + ":" + number_text(row, "count") + "回"; }),
                                        ", ");
    const std::string gaps = js_join(texts_of(coverage, coverage.size(), [&](const Json& row) { return !is_healthy(row); },
                                              [](const Json& row) { return text_or_empty(row, "source") + "=" + text_or_empty(row, "state"); }),
                                     ", ");
    const std::string denied = std::to_string(total(counts, [](const Json& row) { return text_or_empty(row, "action") == "deny"; }));
    const std::vector<std::string> lines = {
        "Ex 防衛デイリーレポート " + day + " (JST) / " + site,
        "HTTP記録: " + std::to_string(total(counts, any)) + "件 / 拒否: " + denied + "件（拒否数＝攻撃数ではありません）",
        "HTTP内訳: " + or_else(js_slice(http, 0, 300), "記録なし・安全判定不可"),
        "検知: " + or_else(found, "記録された兆候なし"),
        "tshark: 要確認の通信先 " + std::to_string(destinations.size()) + "件（IP単位） / 詳細未保存の検知 " + std::to_string(unexplained) + "件",
        "通信内訳: " + or_else(js_slice(js_join(texts_of(destinations, 2, any, summary), "; "), 0, 650), "実IP付きの検知記録なし"),
        "通信履歴: defense/network?day=" + day + "（全件・検知時刻・プロセス。未観測の項目は不明）",
        "tshark観測数: " + metric(metrics, "network_observed_packets") + " / プロセス不明: " + metric(metrics, "network_unattributed_packets"),
        "国別: " + top(metrics, "network_country_"),
        "関連ポート: " + top(metrics, "network_port_"),
        "関連プロセス: " + js_slice(top(metrics, "network_owner_"), 0, 200),
        "監視範囲: " + or_else(js_slice(watched, 0, 180), "観測なし"),
        "不足: " + or_else(js_slice(gaps, 0, 280), "記録上の失敗なし"),
        "tsharkは選択フィールドの観測差分です。ポート・プロセスは宛先への関連付けで重複し、厳密な通信量ではありません。",
    };
    const std::string footer =
        "CF側遮断・キャッシュ・他拠点は未収集。周期観測の間の変化は捕捉できない場合があります。\n侵入なしの証明ではありません。詳細・配信状態はExのdefense/reportsで確認できます。";
    const auto room = 1950 - static_cast<long long>(lapilli::text::js_length(footer)) - 1;
    return js_slice(js_join(lines, "\n"), 0, room) + "\n" + footer;
}

std::string deliver_daily(DefenseStore& store, const std::string& day, const std::string& site, long long at,
                          const std::function<void(const std::string& message)>& send) {
    Json report = store.data(day);
    const std::string message = daily_message(site, report);
    report["message"] = message;
    report["generatedAt"] = at;
    if (!store.claim_report(day, lapilli::json::stringify(report))) return "already_attempted";
    try {
        send(message);
    } catch (const std::exception&) {
        return "unknown";
    }
    store.delivered(day);
    return "sent";
}

} // namespace excubitor::security_defense
