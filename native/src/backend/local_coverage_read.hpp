// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "common/js_object.hpp"
#include "scanner/health_pass.hpp"
#include <algorithm>
#include <set>

namespace excubitor::backend {
// Only resolved, enabled entries of one fully authorized local inventory.
// This subset requires confirmed absence of repository, port and branch.
// No raw catalog, endpoint, launch definition or peer report is accepted.
struct LocalCoverageRow {
    std::string code, name;
    std::optional<std::string> project;
    bool managed;
    std::optional<bool> coverage_override;
    bool candidate, startup;
    std::optional<std::string> instance_state;
    bool auxiliary_fields_confirmed_null;
};
struct LocalCoverageSnapshot {
    std::string node;
    std::vector<LocalCoverageRow> rows;
    std::shared_ptr<const scanner::Snapshot> scan;
};
struct LocalCoverageSource {
    std::function<std::optional<LocalCoverageSnapshot>()> snapshot;
};
// No grant for partial or remote scopes. Replace on any scope/authority change.
using CurrentLocalCoverage = std::function<std::shared_ptr<const LocalCoverageSource>()>;

namespace coverage_detail {
inline bool label(const std::string& text) {
    return !text.empty() && text.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _.-")==std::string::npos;
}
inline std::optional<lapilli::Json> view(LocalCoverageSnapshot input) {
    using lapilli::Json;
    if (!input.scan || !label(input.node)) return {};
    const auto& scan=*input.scan;
    const auto nullable=[](const auto& value){return value ? Json(*value) : Json(nullptr);};
    Json times{{"started_at",nullable(scan.started_at)},{"completed_at",nullable(scan.completed_at)},
               {"duration_ms",nullable(scan.duration_ms)},{"interval_ms",nullable(scan.interval_ms)}};
    std::set<std::string> codes;
    for (const auto& row:input.rows) {
        if (!row.auxiliary_fields_confirmed_null || !label(row.code) || !label(row.name) ||
            (row.project && !label(*row.project)) || (row.instance_state && !label(*row.instance_state)) ||
            !codes.insert(row.code).second) return {};
    }
    std::stable_sort(input.rows.begin(),input.rows.end(),[](const auto& a,const auto& b){
        return js::locale_compare(a.code,b.code)<0;
    });
    Json services=Json::array();
    for (const auto& row:input.rows) {
        Json health{{"state","unknown"},{"reason",nullptr},{"detail",nullptr},
                    {"checked_at",nullptr},{"reported_version",nullptr}};
        if (const auto it=scan.services.find(row.code);it!=scan.services.end()) {
            const auto& result=it->second;
            // Unclassified diagnostics may contain local-only information.
            if (result.detail) {
                const auto& text=*result.detail;
                if (text.size()!=8 || !text.starts_with("HTTP ") || text.find_first_not_of("0123456789",5)!=std::string::npos ||
                    (result.reason!="http" && result.reason!="failed")) return {};
                health["detail"]=text;
            }
            if (!scan.completed_at || result.reported_version ||
                (result.reason!="not_configured" && result.reason!="failed" && result.reason!="http")) return {};
            health["state"]=result.reason=="not_configured" ? "unmonitored" : result.ok ? "up" : "down";
            health["reason"]=result.reason;
            health["checked_at"]=*scan.completed_at;
        }
        services.push_back(Json{{"code",row.code},{"name",row.name},{"project_code",nullable(row.project)},
            {"kind",row.managed?"managed":"observed"},{"covered",row.coverage_override.value_or(true)},
            {"source",row.coverage_override.has_value()?"override":"catalog"},{"repository",nullptr},
            {"server_install_candidate",row.candidate},{"startup",row.startup},
            {"state",row.instance_state.value_or("unknown")},{"port",nullptr},{"git_branch",nullptr},
            {"health",std::move(health)}});
    }
    return Json{{"node",input.node},{"scan",std::move(times)},{"services",std::move(services)}};
}
} // namespace coverage_detail

// Only the isolated loopback relay. The production relay stays unchanged.
inline std::unique_ptr<RelayServer> isolated_local_coverage(CurrentLocalCoverage current) {
    RelayOptions options;
    options.host="127.0.0.1";
    options.local=[current=std::move(current)](const LocalRequest& r)->std::optional<LocalResponse>{
        if (r.method!="GET" || r.path!="/api/v1/federation/coverage") return {};
        const auto gate=browser_gate(r,false);
        if (auto rejected=browser_rejection(gate)) return rejected;
        const LocalResponse denied{403,"application/json; charset=utf-8",R"({"error":"forbidden"})"};
        const LocalResponse failed{500,"application/json; charset=utf-8",R"({"error":"internal_server_error"})"};
        if (gate!=BrowserGate::local || r.proxied || r.has_body || !current) return denied;
        try {
            const auto source=current();
            if (!source) return denied;
            auto input=source->snapshot();
            if (source!=current()) return denied;
            if (!input) return failed;
            const auto view=coverage_detail::view(std::move(*input));
            if (!view) return failed;
            LocalResponse answer;
            answer.body=lapilli::json::stringify(*view);
            if (source!=current()) return denied;
            return answer;
        } catch (...) {
            return failed;
        }
    };
    return std::make_unique<RelayServer>(std::move(options));
}
} // namespace excubitor::backend
