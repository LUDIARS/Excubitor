// Domain: http-api
#include "backend/memory_routes.hpp"

#include "common/json_fields.hpp"
#include "memory/memory_monitor.hpp"

#include <algorithm>
#include <cmath>

namespace excubitor::backend {
namespace {

using lapilli::Json;

/** primarySourceForKind: whose memory counts; wsl and host have one source, named like themselves. */
std::string primary_source_of(const std::string& kind, const Json* service) {
    if (kind == "host" || kind == "wsl") return kind;
    return service == nullptr ? "process" : memory::primary_source(*service);
}

/** At most 80 points and the last one, {t, <key>}. */
Json spark(const std::vector<memory::Point>& points, const char* key) {
    constexpr std::size_t kMax = 80;
    Json out = Json::array();
    const auto add = [&](const memory::Point& point) { out.push_back(Json{{"t", point.t}, {key, point.value}}); };
    if (points.size() <= kMax) {
        for (const auto& point : points) add(point);
        return out;
    }
    const double step = static_cast<double>(points.size()) / kMax;
    for (std::size_t i = 0; i < kMax; ++i) add(points[static_cast<std::size_t>(std::floor(static_cast<double>(i) * step))]);
    add(points.back());
    return out;
}

/** budgetFor */
Json budget_view(const Json& catalog, const Json* service, const Json& rss, const Json& cpu) {
    const auto limit = [&](const char* own, const char* common, double fallback) -> std::optional<double> {
        if (service == nullptr) return std::nullopt;
        const Json* memory = fields::member(*service, "memory");
        if (const auto value = memory == nullptr ? std::nullopt : fields::number(*memory, own)) return value;
        const Json* config = fields::member(catalog, "memory_monitor");
        return config == nullptr ? fallback : fields::number(*config, common).value_or(fallback);
    };
    auto rss_limit = limit("rss_budget_mb", "default_service_rss_budget_mb", 1024);
    if (rss_limit) *rss_limit *= 1024 * 1024;
    const auto cpu_limit = limit("cpu_budget_pct", "default_service_cpu_budget_pct", 80);
    const auto within = [](const std::optional<double>& most, const Json& value) {
        return most && value.is_number() ? Json(value.get<double>() <= *most) : Json(nullptr);
    };
    const Json rss_ok = within(rss_limit, rss);
    const Json cpu_ok = within(cpu_limit, cpu);
    Json out = Json::object();
    out["rss_budget_bytes"] = fields::or_null(rss_limit);
    out["cpu_budget_pct"] = fields::or_null(cpu_limit);
    out["rss_ok"] = rss_ok;
    out["cpu_ok"] = cpu_ok;
    out["ok"] = rss_ok.is_null() && cpu_ok.is_null() ? Json(nullptr) : Json(rss_ok != Json(false) && cpu_ok != Json(false));
    return out;
}

/** The card of one target; `rows` are its newest samples, one for each source. */
Json card(const Json& catalog, const std::vector<const Json*>& rows, db::SharedDatabase& database, long long now) {
    const std::string kind = (*rows[0])["target_kind"].get<std::string>();
    const std::string key = (*rows[0])["target_key"].get<std::string>();
    const Json* service = find_service(catalog, key);
    const std::string source = primary_source_of(kind, service);
    const auto of_source = [&rows](const std::string& wanted) -> const Json* {
        for (const Json* row : rows) {
            if ((*row)["source"] == wanted) return row;
        }
        return nullptr;
    };
    const Json* primary = of_source(source);
    const Json& main = primary != nullptr ? *primary : *rows[0];
    const Json* metrics = of_source("metrics");
    const auto metric = [metrics](const char* column) { return metrics == nullptr ? Json(nullptr) : (*metrics)[column]; };

    const memory::LeakOptions options =
        kind == "wsl" ? memory::wsl_leak_options(catalog) : memory::service_leak_options(service == nullptr ? Json::object() : *service);
    memory::SeriesQuery query{kind, key, static_cast<double>(now) - options.window_ms, source, std::nullopt};
    if (kind == "service") {
        query.since_ms = std::max(query.since_ms, fields::number(main, "service_started_at").value_or(0));
        query.instance_id = fields::text(main, "service_instance_id");
    }
    const Json series = memory::query_series(database, query);
    const auto rss = memory::points_of(series, "rss");

    Json out = Json::object();
    out["target_kind"] = kind;
    out["target_key"] = key;
    out["name"] = kind == "host" ? "マシン全体" : service != nullptr ? fields::text(*service, "name").value_or(key) : key;
    out["primary_source"] = source;
    out["rss_bytes"] = main["rss_bytes"];
    out["heap_used_bytes"] = metric("heap_used_bytes");
    out["heap_total_bytes"] = metric("heap_total_bytes");
    out["external_bytes"] = metric("external_bytes");
    out["array_buffers_bytes"] = metric("array_buffers_bytes");
    out["cpu_pct"] = main["cpu_pct"];
    out["pid"] = main["pid"];
    out["detail"] = lapilli::json::try_parse(fields::text_or_empty(main, "detail")).value_or(Json(nullptr));
    out["sampled_at"] = main["sampled_at"];
    // The whole machine's memory has no leak of its own.
    out["leak"] = memory::detect_leak(kind == "host" ? std::vector<memory::Point>{} : rss, options).to_json();
    out["spark"] = spark(rss, "rss");
    out["cpu_spark"] = spark(memory::points_of(series, "cpu"), "cpu");
    out["budget"] = budget_view(catalog, service, main["rss_bytes"], main["cpu_pct"]);
    return out;
}

Json summary(const Json& catalog, db::SharedDatabase& database, long long now) {
    const Json latest = memory::latest_samples(database);
    std::vector<std::vector<const Json*>> targets;
    std::map<std::pair<std::string, std::string>, std::size_t> index;
    for (const Json& row : latest) {
        const auto [found, added] = index.try_emplace({row["target_kind"].get<std::string>(), row["target_key"].get<std::string>()}, targets.size());
        if (added) targets.emplace_back();
        targets[found->second].push_back(&row);
    }
    std::vector<Json> cards;
    for (const auto& rows : targets) cards.push_back(card(catalog, rows, database, now));
    const auto rank = [](const Json& value) {
        const std::string verdict = value["leak"]["verdict"].get<std::string>();
        return verdict == "leaking" ? 0 : verdict == "suspect" ? 1 : 2;
    };
    std::stable_sort(cards.begin(), cards.end(), [&rank](const Json& a, const Json& b) {
        if (rank(a) != rank(b)) return rank(a) < rank(b);
        return fields::number(a, "rss_bytes").value_or(0) > fields::number(b, "rss_bytes").value_or(0);
    });
    Json out{{"services", Json::array()}, {"wsl", Json::array()}, {"host", nullptr}};
    for (Json& value : cards) {
        const std::string kind = value["target_kind"].get<std::string>();
        if (kind == "service") out["services"].push_back(std::move(value));
        else if (kind == "wsl") out["wsl"].push_back(std::move(value));
        else if (out["host"].is_null()) out["host"] = std::move(value);
    }
    return out;
}

} // namespace

void add_memory_routes(ApiRouter& router, const CatalogState& catalog, db::SharedDatabase& database, std::function<long long()> now_ms) {
    router.add("GET", "/api/v1/memory/summary",
               [&catalog, &database, now_ms](const ApiRequest&) { return json_response(summary(*catalog.get(), database, now_ms())); });
    router.add("GET", "/api/v1/memory/series", [&database, now_ms](const ApiRequest& request) {
        const std::string key = request.query_value("key").value_or("");
        if (key.empty()) return json_response(Json{{"error", "key_required"}}, 400);
        const auto given = [&request](const char* name) {
            const auto value = request.query_value(name);
            return value && !value->empty() ? value : std::nullopt;
        };
        const std::string kind = request.query_value("kind").value_or("service");
        const double window = request.window_minutes();
        const auto source = given("source");
        Json series = memory::query_series(database, {kind, key, static_cast<double>(now_ms()) - window * 60000, source, given("instance_id")});
        return json_response(Json{{"kind", kind}, {"key", key}, {"window_min", window}, {"source", fields::or_null(source)}, {"series", std::move(series)}});
    });
}

} // namespace excubitor::backend
