// Domain: http-api
#include "backend/overview_cache.hpp"
#include "backend/recent_logs.hpp"
#include <lapilli/js_math.hpp>
#include <lapilli/url.hpp>
#include <algorithm>
#include <cmath>
#include "local_control/client.hpp"
#include "local_control/transport.hpp"
#include "backend/monitor_reads.hpp"
#include "process/port_cache.hpp"
#include "backend/health_cache.hpp"
#include "backend/browser_guard.hpp"
#include "backend/series_read.hpp"
#include "backend/error_rules.hpp"
#include "backend/daily_read.hpp"
#include "backend/daily_save.hpp"
#include "backend/memory_summary.hpp"
#include "backend/native_owned.hpp"
#include "backend/corpus_manifest.hpp"
#include "process/service_version.hpp"
#include <lapilli/text.hpp>
#include <lapilli/crypto.hpp>
#include <utility>

namespace excubitor::backend {

using lapilli::Json;

BootInfo boot_info(const env::Reader& env, bool service, bool safe, bool no_logs, const std::string& hostname) {
    BootInfo info;
    info.service = service || env.get("EXCUBITOR_SERVICE_MODE") == "1";
    info.safe = !info.service && (safe || env.get("EXCUBITOR_SAFE_MODE") == "1");
    info.log_safe = no_logs || env.get("EXCUBITOR_LOG_SAFE_MODE") == "1";
    info.node = lapilli::text::js_trim(env.get("EXCUBITOR_NODE_NAME").value_or(""));
    if (info.node.empty()) info.node = hostname;
    for (const auto* key : {"EXCUBITOR_SERVICE_VERSION"}) {
        if (auto version = process::normalized_version_component(env.get(key).value_or(""))) {
            info.version = *version;
            return info;
        }
    }
    info.version = "unknown";
    return info;
}

HealthCache::HealthCache(long long self_pid, std::optional<std::string> token, const BootInfo& boot,
                         const std::string& started_at )
    : manifest_(corpus_manifest(boot.version)), body_{{"ok", true}, {"service", "excubitor"}, {"version", boot.version}, {"pid", self_pid},
            {"instance_token", token ? Json(*token) : Json()}, {"safe_mode", boot.safe},
            {"log_safe_mode", boot.log_safe}, {"started_at", started_at}} {}

void HealthCache::set_version(const std::string& version) {
    std::lock_guard lock(mutex_);
    body_["version"] = version;
}

void HealthCache::set_monitor_checked_at(const std::string& at) {
    std::lock_guard lock(mutex_);
    body_["monitor_checked_at"] = at;
}

std::string HealthCache::answer() const {
    std::lock_guard lock(mutex_);
    return lapilli::json::stringify(body_);
}

LocalResponse observed_list(const process::PortReportCache& ports, std::string_view target) {
    if (target!="/api/v1/ports" && target!="/api/v1/services")
        return LocalResponse{403,"application/json",R"({"error":"denied"})"};
    const auto snapshot = ports.view().fresh();
    if (!snapshot || !snapshot->service_list())
        return LocalResponse{503,"application/json",R"({"error":"observation_unavailable"})"};
    const auto& body = target == "/api/v1/ports" ? snapshot->report() : *snapshot->service_list();
    return LocalResponse{200,"application/json",lapilli::json::stringify(body)};
}

namespace {
// src/index.ts local-control/status. Never activate the supervisor, enqueue a
// mutation or take an endpoint/actor/operation id from HTTP. Status bodies can
// contain instance identity and are never logged here.
LocalResponse local_status(const std::string& endpoint) {
    namespace lc = excubitor::local_control;
    auto unavailable = [](const std::string& message) {
        LocalResponse out;
        out.status = 503;
        out.body = lapilli::json::stringify(Json{{"ok",false},{"error","local_control_unavailable"},
            {"message",message},{"cli","excubitorctl excubitor status --json"}});
        return out;
    };
    constexpr auto absent = "local-control returned no Excubitor status";
    try {
        lc::ClientOptions options;
        options.endpoint = endpoint;
        options.timeout = std::chrono::milliseconds(1000);
        lc::RequestInput request;
        request.target = lc::Target::excubitor();
        request.action = "status";
        request.actor = "excubitor-api";
        const auto response = lc::request_local_control(request,options);
        if (response.contains("payload") && response.at("payload").at("kind") == "excubitor-status") {
            LocalResponse out;
            out.body = lapilli::json::stringify(Json{{"ok",true},{"supervisor",response.at("payload")}});
            return out;
        }
        if (response.contains("error")) return unavailable(response.at("error").at("message").get<std::string>());
    } catch (const lc::TransportError& error) {
        return unavailable(error.what());
    } catch (const std::exception&) {
        // A malformed frame or unmatched operation is not a source of display text.
    }
    return unavailable(absent);
}
} // namespace

std::optional<LocalResponse> RecentLogs::read(const LocalRequest& r) const {
    constexpr std::string_view prefix="/api/v1/services/", suffix="/logs/recent";
    const std::string_view path=r.path;
    const bool cross = cross_service_ && path == "/api/v1/logs/recent";
    std::optional<std::string> code;
    if (!cross) {
        if (!path.starts_with(prefix) || !path.ends_with(suffix) || path.size()<=prefix.size()+suffix.size())
            return std::nullopt;
        code.emplace(path.substr(prefix.size(),path.size()-prefix.size()-suffix.size()));
    }
    auto result=[](int status,const Json& body) {
        LocalResponse out;
        out.status=status;
        out.body=lapilli::json::stringify(body);
        return out;
    };
    auto unavailable=[&] { return result(503,Json{{"error","logs_unavailable"}}); };
    std::lock_guard lock(mutex_);
    if (!ring_ || allowed_.empty() || (code && (!allowed_.contains(*code) || *code=="." || *code==".." ||
        code->find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")!=code->npos)))
        return result(403,Json{{"error","forbidden"}});
    const auto pos=r.target.find('?');
    const auto params=pos==r.target.npos ? lapilli::url::QueryList{} :
        lapilli::url::parse_query(std::string_view(r.target).substr(pos));
    log::Filter filter;
    if (cross) {
        // src/log/sse.ts parseCodes narrows a pre-scoped ring. Never use
        // request codes to discover services, open files or allocate IDs.
        const auto raw = lapilli::url::query_get(params,"codes").value_or("");
        std::string_view rest(raw);
        while (!rest.empty()) {
            const auto comma = rest.find(',');
            const auto name = lapilli::text::js_trim(rest.substr(0,comma));
            if (!name.empty()) {
                if (!filter.codes) filter.codes.emplace();
                filter.codes->insert(name);
            }
            if (comma == rest.npos) break;
            rest.remove_prefix(comma+1);
        }
        for (const auto& name : allowed_)
            if ((!filter.codes || filter.codes->contains(name)) && !ready_.contains(name)) return unavailable();
    } else if (!ready_.contains(*code)) return unavailable();
    const double fallback = cross ? 300. : 200.;
    const auto param = lapilli::url::query_get(params,"limit");
    const double raw = param ? lapilli::js_math::js_to_number(*param) : fallback;
    const double bound = std::isfinite(raw) ? std::clamp(raw,1.,cross ? 5000. : 2000.) : fallback;
    // Global stops after reaching the bound, per-service uses Array.slice.
    const auto limit = static_cast<std::size_t>(cross ? std::ceil(bound) : bound);
    Json rows=Json::array();
    for (const auto& e:ring_->recent(filter,limit,code)) {
        const auto text=log::literal_text(e.summary.literal);
        if (text.empty()) return unavailable();
        const auto level=log::level_text(e.summary.level);
        rows.push_back(Json{{"id",e.id},{"code",e.code},{"channel",e.channel==log::Channel::err?"stderr":"stdout"},
                            {"ts",e.time_ms},{"level",level.empty()?Json(nullptr):Json(level)},{"line",text}});
    }
    return result(200,Json{{"logs",std::move(rows)}});
}

RelayOptions backend_routes(const HealthCache& health,
                            bool site_policy, std::string series_db, bool read_only,
                            std::shared_ptr<MemorySummary> summary, std::shared_ptr<OverviewCache> overview,
                            std::shared_ptr<const process::PortReportCache> ports,
                            std::shared_ptr<const MonitorReads> monitors, std::string status_endpoint,
                            std::shared_ptr<const RecentLogs> logs, bool error_tasks) {
    RelayOptions options;
    // The optional supervisor view runs only after any configured Access
    // verifier. A site policy keeps its existing delegation path.
    auto supervised = summary && summary->supervised() ? std::move(summary) : nullptr;
    if ((supervised || error_tasks || logs || monitors || !status_endpoint.empty()) && !site_policy) {
        options.monitor_read = [source = std::move(monitors), read_only, endpoint = std::move(status_endpoint),
                                supervised = std::move(supervised), db = series_db,
                                logs = std::move(logs), error_tasks](const LocalRequest& r) -> std::optional<LocalResponse> {
            if (!guarded_path(r.path) || r.proxied || r.has_body ||
                (r.method != "GET" && r.method != "HEAD") || browser_gate(r, false) != BrowserGate::local)
                return std::nullopt;
            if (supervised && r.path == "/api/v1/memory/summary")
                return supervised->read(db, read_only);
            if (error_tasks && !db.empty() && r.method == "GET" && r.path == "/api/v1/error-tasks")
                return error_tasks_read(db, r.target);
            if (logs) {
                if (auto response=logs->read(r)) return response;
            }
            if (!endpoint.empty() && r.path == "/api/v1/local-control/status") return local_status(endpoint);
            if (!source || (read_only && r.path != "/api/v1/processes/snapshot")) return std::nullopt;
            return source->read(r);
        };
    }
    options.local = [&health, site_policy, series_db = std::move(series_db), read_only,
                     ports = std::move(ports), summary = std::move(summary), overview = std::move(overview)](const LocalRequest& request) -> std::optional<LocalResponse> {
        if (request.path.rfind(kNativeInternalPrefix, 0) == 0) {
            LocalResponse response;
            response.status = 404;
            response.body = R"({"error":"not_found"})";
            return response;
        }
        if (guarded_path(request.path)) {
            const auto gate = browser_gate(request, site_policy);
            if (gate == BrowserGate::delegate) return std::nullopt;
            if (auto denied = browser_rejection(gate)) return denied;
        }
        // Writes requiring a scheduler remain unavailable until its ownership is established.
        if (request.method != "GET" && request.method != "HEAD") return std::nullopt;
        if (!series_db.empty() && guarded_path(request.path)) {
            // Site-specific policy already delegated above. Never use the
            // loopback-only read path for a forwarded request.
            if (request.proxied) {
                if (!read_only) return std::nullopt;
                return browser_rejection(BrowserGate::invalid_host);
            }
            if (ports && read_only && !site_policy &&
                (request.target == "/api/v1/ports" || request.target == "/api/v1/services")) {
                return observed_list(*ports,request.target);
            }
            if (overview && request.path == "/api/v1/overview") {
                return overview->read();
            }
            if (request.path == "/api/v1/daily-update")
                return daily_read(series_db,read_only);
            if (request.path == "/api/v1/error-rules")
                return error_rules_read(series_db,read_only);
            if (summary && request.path == "/api/v1/memory/summary")
                return summary->read(series_db, read_only);
            if (auto result = series_read(request, series_db)) return result;
        }
        if (!read_only && request.path == "/.well-known/corpus-service.json") {
            LocalResponse response;
            response.body = health.manifest();
            return response;
        }
        if (request.path != "/health") return std::nullopt;
        LocalResponse response;
        response.body = health.answer();
        return response;
    };
    return options;
}

} // namespace excubitor::backend
