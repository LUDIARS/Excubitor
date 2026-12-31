// Domain: http-api
#include <lapilli/http/client.hpp>
#include "backend/monitor_reads.hpp"
#include <lapilli/text.hpp>
#include "backend/service_list.hpp"
#include "scanner/health_pass.hpp"
#include "backend/series_read.hpp"
#include "scanner/downtime.hpp"
#include <lapilli/js_math.hpp>
#include <lapilli/url.hpp>
#include <algorithm>
#include <cmath>

namespace excubitor::backend {
using lapilli::Json;
namespace {
using namespace lapilli::url;
template<class T> Json nullable(const std::optional<T>& v) { return v ? Json(*v) : Json(nullptr); }
Json number(const db::Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return *integer;
    if (const auto* real = std::get_if<double>(&value); real && std::isfinite(*real)) return *real;
    return nullptr;
}

Json memory(db::Database& database, const std::string& kind, const std::string& key, double window,
            double since, const std::string& source, const std::string& instance) {
    std::string sql = "SELECT sampled_at,rss_bytes,heap_used_bytes,heap_total_bytes,external_bytes,array_buffers_bytes,cpu_pct "
                      "FROM memory_samples WHERE target_kind=? AND target_key=? AND sampled_at>=?";
    // better-sqlite3 binds a NaN cutoff as NULL. Still run the SELECT:
    // a missing table or unreadable database must not look like no samples.
    std::vector<db::Value> params{kind,key,std::isnan(since) ? db::Value{} : db::Value{since}};
    if (!source.empty()) {
        sql += " AND source=?";
        params.emplace_back(source);
    }
    if (!instance.empty()) {
        sql += " AND service_instance_id=?";
        params.emplace_back(instance);
    }
    Json series = Json::array();
    for (const auto& row : database.all(sql + " ORDER BY sampled_at ASC",params)) {
        series.push_back(Json{{"t",number(row[0])},{"rss",number(row[1])},{"heap_used",number(row[2])},
                              {"heap_total",number(row[3])},{"external",number(row[4])},
                              {"array_buffers",number(row[5])},{"cpu",number(row[6])}});
    }
    return Json{{"kind",kind},{"key",key},{"window_min",std::isnan(window) ? Json(nullptr) : Json(window)},
                {"source",source.empty() ? Json(nullptr) : Json(source)},{"series",std::move(series)}};
}

Json downtime_view(const scanner::Downtime& d) {
    return Json{{"window_ms",d.window_ms},{"downtime_ms",d.downtime_ms},{"uptime_ratio",nullable(d.uptime_ratio)},
                        {"incidents",d.incidents},{"current_down_since",nullable(d.current_down_since)},
                        {"current_down_ms",d.current_down_ms},{"last_probe_at",nullable(d.last_probe_at)},
                        {"last_ok_at",nullable(d.last_ok_at)},{"last_down_at",nullable(d.last_down_at)}};
}

Json liveness(db::Database& db, const std::string& code, double window, std::int64_t now) {
    const auto width = window * 60000;
    // One read transaction keeps the series and duration estimate on the same snapshot.
    db.exec("BEGIN");
    const auto rows = db.all(
        "SELECT lh.probed_at,lh.ok FROM liveness_history lh "
        "JOIN service_instances si ON si.id=lh.service_instance_id JOIN services s ON s.id=si.service_id "
        "WHERE s.code=? AND lh.probed_at>=? ORDER BY lh.probed_at ASC LIMIT 2000",
        {code,static_cast<double>(now)-width});
    const auto summaries = scanner::read_downtime(db,{code},now,static_cast<std::int64_t>(width));
    db.exec("COMMIT");
    Json series = Json::array();
    double sum = 0;
    for (const auto& row : rows) {
        auto ok = number(row[1]);
        sum += ok.get<double>();
        series.push_back(Json{{"t",number(row[0])},{"ok",ok}});
    }
    Json sample = rows.empty() ? Json(nullptr) : Json(sum / static_cast<double>(rows.size()));
    Json downtime = nullptr, uptime = sample;
    if (auto it = summaries.find(code); it != summaries.end()) {
        const auto& d = it->second;
        if (d.uptime_ratio) uptime = *d.uptime_ratio;
        downtime = downtime_view(d);
    }
    return Json{{"code",code},{"window_min",window},{"uptime_ratio",uptime},{"sample_uptime_ratio",sample},
                {"downtime",std::move(downtime)},{"series",std::move(series)}};
}

LocalResponse reply(int status, const Json& body) {
    LocalResponse r;
    r.status = status;
    r.body = lapilli::json::stringify(body);
    return r;
}
} // namespace

namespace {
const Json* metric_port(const Json& service) {
    for (auto key : {"backend_port", "ports", "port", "frontend_port"}) {
        if (!service.contains(key)) continue;
        const auto& value = service.at(key);
        if (value.is_number() && std::string_view(key) != "ports") return &value;
        if (std::string_view(key) != "ports" || !value.is_array()) continue;
        for (const auto& item : value) {
            if (!item.contains("role")) continue;
            const auto& role = item.at("role");
            if (role != "backend" && role != "api" && role != "service") continue;
            if (item.contains("port") && item.at("port").is_number()) return &item.at("port");
            break;
        }
    }
    if (service.contains("ports") && service.at("ports").is_array() && !service.at("ports").empty()) {
        const auto& first = service.at("ports").front();
        if (first.contains("port") && first.at("port").is_number()) return &first.at("port");
    }
    return nullptr;
}

std::string metric_target(const std::string& target) {
    const auto pos = target.find('?');
    std::string result = "/v1/instrumentation/functions";
    if (pos == target.npos) return result;
    const auto params = parse_query(std::string_view(target).substr(pos));
    QueryList filtered;
    for (auto key : {"limit","kind","domain","sort","service"}) {
        if (auto value = query_get(params,key); value && !value->empty()) filtered.emplace_back(key,*value);
    }
    return filtered.empty() ? result : result + "?" + serialize_query(filtered);
}

Json metric_body(const std::string& text) {
    if (text.empty()) return nullptr;
    if (auto value = lapilli::json::try_parse(text)) return *value;
    return lapilli::text::to_utf16(text).size() > 4000 ? lapilli::text::js_slice(text,0,4000) + "..." : text;
}
} // namespace

// This adapter is never installed by default. The caller pins one service
// generation and owns the lifetime of its loopback listener.
std::shared_ptr<const MonitorReads> bind_function_metrics(
        std::string code, std::uint16_t port, std::function<bool()> still_owned) {
    if (!still_owned || code.empty() || code=="." || code==".." ||
        code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")!=code.npos ||
        !port) throw std::invalid_argument("invalid metric registration");

    auto reader = std::make_shared<MonitorReads>();
    reader->catalog = std::make_shared<const Json>(Json{{"services",Json::array({
        Json{{"code",code},{"backend_port",port}}
    })}});
    reader->fetch = [code=std::move(code),port,owned=std::move(still_owned)]
            (std::uint16_t selected,const std::string& target) -> std::optional<MetricResponse> {
        constexpr std::string_view path="/v1/instrumentation/functions";
        const auto q=target.find('?');
        if (selected!=port || std::string_view(target).substr(0,q)!=path ||
            target.find_first_of("\r\n#")!=target.npos) return std::nullopt;
        if (q!=target.npos) {
            for (const auto& [key,value]:parse_query(std::string_view(target).substr(q+1)))
                if (key=="service" && value!=code) return std::nullopt;
        }
        try {
            if (!owned()) return std::nullopt;
            lapilli::http::ClientRequest request;
            request.url="http://127.0.0.1:"+std::to_string(port)+target;
            request.pinned_addresses=std::vector<std::string>{"127.0.0.1"};
            request.headers={{"Accept","application/json"}};
            request.redirect=lapilli::http::RedirectMode::error;
            request.connect_timeout=request.timeout=std::chrono::seconds(10);
            auto result=lapilli::http::fetch(request);
            if (!owned()) return std::nullopt;
            return MetricResponse{result.status,{},std::move(result.body)};
        } catch (const std::exception&) {
            return std::nullopt;
        }
    };
    return reader;
}

std::optional<LocalResponse> MonitorReads::read(const LocalRequest& r) const {
    if (r.path == "/api/v1/processes/snapshot") {
        if (!snapshot || !now_ms) return std::nullopt;
        const auto sample = snapshot();
        const auto now = now_ms();
        if (!sample || sample->sampled_at < 0 || now < 0 || now - sample->sampled_at > 150000)
            return reply(503,Json{{"error","process_snapshot_unavailable"}});
        Json rows = Json::array();
        for (const auto& p : sample->processes)
            rows.push_back(Json{{"pid",p.pid},{"ppid",p.ppid},{"rss",p.rss},{"cpu_ms",nullable(p.cpu_ms)},
                                {"name",p.name},{"started_at",nullable(p.started_at)},{"command_line",p.command_line}});
        return reply(200,Json{{"sampled_at",sample->sampled_at},{"processes",std::move(rows)}});
    }
    constexpr std::string_view prefix = "/api/v1/services/", suffix = "/function-metrics";
    const std::string_view path = r.path;
    if (!catalog || !fetch || !catalog->contains("services") || !catalog->at("services").is_array() ||
        !path.starts_with(prefix) || !path.ends_with(suffix) || path.size() <= prefix.size()+suffix.size())
        return std::nullopt;
    const std::string code(path.substr(prefix.size(),path.size()-prefix.size()-suffix.size()));
    if (code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != code.npos ||
        code == "." || code == "..") return std::nullopt;
    const auto& services = catalog->at("services");
    const auto svc = std::find_if(services.begin(),services.end(),[&](const Json& s) {
        return s.contains("code") && s.at("code") == code;
    });
    if (svc == services.end()) return reply(404,Json{{"error","service_not_found"},{"code",code}});
    const auto* selected = metric_port(*svc);
    if (!selected) return reply(400,Json{{"error","function_metrics_unavailable"},{"code",code},
                                          {"message","service has no local port configured"}});
    const double n = selected->get<double>();
    if (!(n >= 1 && n <= 65535 && std::floor(n) == n)) return std::nullopt;
    const auto port = static_cast<std::uint16_t>(n);
    const auto target = metric_target(r.target);
    const auto url = "http://127.0.0.1" + (":" + std::to_string(port)) + target;
    const auto upstream = fetch(port,target);
    if (!upstream) return reply(502,Json{{"error","function_metrics_request_failed"},{"code",code},
                                         {"source_url",url},{"message","fetch failed"}});
    auto body = metric_body(upstream->body);
    if (upstream->status < 200 || upstream->status >= 300) {
        const Json* message = &body;
        if (body.contains("message") && !body.at("message").is_null()) message = &body.at("message");
        else if (body.contains("error")) message = &body.at("error");
        return reply(502,Json{{"error","function_metrics_upstream_failed"},{"code",code},{"source_url",url},
                              {"status",upstream->status},{"message",message->is_string() ? *message : Json(upstream->status_text)},
                              {"upstream",body}});
    }
    return reply(200,Json{{"code",code},{"source_url",url},{"snapshot",std::move(body)}});
}

Json process_series(db::Database& db, const std::string& code, std::int64_t now, int minutes,
                    const std::optional<std::string>& instance) {
    if (code.empty()) return Json{{"error","key_required"}};
    if (now < 0) throw std::invalid_argument("negative timestamp");
    const int window = std::clamp(minutes,1,1440);
    return memory(db,"service",code,window,static_cast<double>(now)-window*60000,"process",instance.value_or(""));
}

std::optional<LocalResponse> series_read(const LocalRequest& r, const std::string& path) {
    constexpr std::string_view prefix = "/api/v1/services/", suffix = "/liveness";
    const std::string_view route = r.path;
    const bool is_memory = route == "/api/v1/memory/series";
    std::string code;
    if (!is_memory) {
        if (!route.starts_with(prefix) || !route.ends_with(suffix) || route.size() <= prefix.size()+suffix.size() ||
            route.find('/',prefix.size()) != route.size()-suffix.size()) return std::nullopt;
        auto decoded = decode_uri_component(route.substr(prefix.size(),route.size()-prefix.size()-suffix.size()));
        if (!decoded || decoded->find_first_of("/\\") != decoded->npos || decoded->find('\0') != decoded->npos)
            return std::nullopt;
        code = *decoded;
    }
    const auto pos = r.target.find('?');
    const auto q = pos == r.target.npos ? QueryList{} : parse_query(std::string_view(r.target).substr(pos));
    const auto key = query_get(q,"key").value_or("");
    if (is_memory && key.empty()) return reply(400,Json{{"error","key_required"}});
    const double window = std::clamp(lapilli::js_math::js_to_number(query_get(q,"window_min").value_or("120")),1.,1440.);
    if (!is_memory && !std::isfinite(window)) return std::nullopt;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    try {
        db::Database db(path,db::Database::Mode::read_only);
        db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF");
        if (!is_memory) return reply(200,liveness(db,code,window,now));
        return reply(200,memory(db,query_get(q,"kind").value_or("service"),key,window,
                                static_cast<double>(now)-window*60000,query_get(q,"source").value_or(""),
                                query_get(q,"instance_id").value_or("")));
    } catch (const db::SqliteError&) {
        return reply(503,Json{{"error","observation_unavailable"}});
    }
}

namespace {
Json service_rows(const std::vector<db::Row>& rows, const std::map<std::string, scanner::Downtime>& summaries,
                  const process::PortSnapshot& snapshot, const std::string& hostname) {
    Json services = Json::array();
    std::map<std::string, Json> owners;
    for (const auto& r : rows) {
        const auto text = [&](size_t i) { return nullable(db::as_text(r.at(i))); };
        const auto code = db::as_text(r[1]).value();
        const auto host = db::as_text(r[18]);
        const auto ok = db::as_integer(r[15]);
        const auto raw = db::as_text(r[17]);
        Json reason = nullptr, detail = nullptr;
        if (raw) {
            auto parsed = lapilli::json::try_parse(*raw);
            if (!parsed || !(parsed->is_object() || parsed->is_array())) detail = *raw;
            else {
                if (parsed->contains("reason") && parsed->at("reason").is_string()) reason = parsed->at("reason");
                if (parsed->contains("detail") && parsed->at("detail").is_string()) detail = parsed->at("detail");
            }
        }
        Json item{{"id",text(0)},{"code",code},{"name",text(2)},
                  {"catalog_snapshot",lapilli::json::parse(db::as_text(r[3]).value())},
                  {"state",db::as_text(r[5]).value_or("unknown")},{"docker_id",text(7)},
                  {"last_seen_at",number(r[8])},{"git_branch",text(9)},{"git_hash",text(10)},
                  {"git_dirty",number(r[11])},{"package_version",text(12)},{"disk_version",text(13)},
                  {"reported_version",text(14)},
                  {"version_reconcile",scanner::reconcile_status(db::as_text(r[13]),db::as_text(r[14]))}};
        auto fields = snapshot.service_fields(Json{{"catalog_snapshot",text(3)},{"port",number(r[20])},
            {"pid",number(r[6])},{"docker_id",text(7)},{"host_hostname",text(18)},{"health_ok",number(r[15])}},hostname);
        for (auto key : {"port","observed_port","port_source","port_mismatch"}) item[key] = fields.at(key);
        owners[code] = std::move(fields);
        item["host"] = host && !host->empty() ? Json{{"hostname",*host},{"name",text(19)}} : Json(nullptr);
        item["health_ok"] = ok ? Json(*ok != 0) : Json(nullptr);
        item["health_reason"] = reason;
        item["health_detail"] = detail;
        item["health_checked_at"] = number(r[16]);
        services.push_back(std::move(item));
    }
    // index.ts uses the final ownership by code, but the port of each row.
    for (size_t i = 0; i < rows.size(); ++i) {
        auto& item = services.at(i);
        const auto code = db::as_text(rows[i][1]).value();
        const auto& fields = owners.at(code);
        for (auto key : {"port_owner","port_holder_pids","health_trusted","port_owner_reason"})
            item[key] = fields.at(key);
        auto summary = summaries.find(code);
        item["downtime_24h"] = summary == summaries.end() ? Json(nullptr) : downtime_view(summary->second);
        item["updated_at"] = number(rows[i][4]);
    }
    return Json{{"services",std::move(services)}};
}
} // namespace

process::PortCapture service_capture(const std::string& path, std::int64_t epoch_ms,
                                     std::string hostname, process::PortCapture batch) {
    db::Database database(path, db::Database::Mode::read_only);
    database.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
    auto rows = database.all(R"SQL(
        SELECT s.id,s.code,s.name,s.catalog_snapshot,s.updated_at,
               si.state,si.pid,si.docker_id,si.last_seen_at,si.git_branch,si.git_hash,si.git_dirty,
               si.package_version,si.disk_version,si.reported_version,
               lh.ok,lh.probed_at,lh.detail,h.hostname,h.name,si.port
        FROM services s
        LEFT JOIN service_instances si ON si.service_id=s.id
        LEFT JOIN liveness_history lh ON lh.id=(
            SELECT l.id FROM liveness_history l WHERE l.service_instance_id=si.id
            ORDER BY l.probed_at DESC,l.id DESC LIMIT 1)
        LEFT JOIN hosts h ON h.id=si.host_id
        WHERE s.is_active=1 ORDER BY s.code ASC
    )SQL");
    std::vector<std::string> codes;
    auto& states = batch.states.emplace();
    for (const auto& row : rows) {
        codes.push_back(db::as_text(row[1]).value());
        states[codes.back()] = db::as_text(row[5]).value_or("unknown");
    }
    auto summaries = scanner::read_downtime(database, codes, epoch_ms);
    database.exec("COMMIT");
    batch.assemble_services = [rows=std::move(rows), summaries=std::move(summaries),
                               hostname=std::move(hostname)](const process::PortSnapshot& snapshot) {
        return service_rows(rows, summaries, snapshot, hostname);
    };
    return batch;
}
} // namespace excubitor::backend
