// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/colab_receipt.hpp"

namespace excubitor::offline {
inline Json active_state(const std::string& file,const std::optional<ColabSelection>& selected) {
    Json state=nullptr;
    db::Database db(file,db::Database::Mode::read_only);
    // Do not load an unselected job. Both queries share one SQLite snapshot.
    db.exec("BEGIN");
    const auto active=db.all("SELECT id,active FROM colab_site_jobs WHERE active IS NOT 0 LIMIT 2");
    if (!active.empty()) {
        colab_detail::require(selected && active.size()==1 &&
            std::get<std::int64_t>(active.front().at(1))==1 &&
            std::get<std::string>(active.front().at(0))==selected->id);
        const auto rows=db.all("SELECT state FROM colab_site_jobs WHERE active=1 AND id=?1 "
                               "AND length(CAST(state AS BLOB))<=65536",{selected->id});
        colab_detail::require(rows.size()==1);
        state=lapilli::json::parse(std::get<std::string>(rows.front().at(0)),{65536,4096,32});
        colab_detail::require(state.is_object());
    }
    return state;
}

// Only for a dedicated local listener with a known empty settings object.
// No runner, readiness probe, recovery, or artifact reads. Active rows require a fixed selection.
inline backend::RelayOptions isolated_colab(Reads& reads,std::uint64_t generation,
        std::string file,std::optional<Json> settings,
        std::function<std::shared_ptr<const Local>()> current,
        std::optional<ColabSelection> selected=std::nullopt) {
    namespace be=backend;
    const bool unconfigured=settings && settings->is_object() && settings->empty();
    be::RelayOptions options;
    options.local=[&reads,generation,file=std::move(file),unconfigured,selected=std::move(selected),current=std::move(current)]
        (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
        const be::LocalResponse deny{403,"application/json",R"({"error":"colab_loopback_required"})"};
        if (r.path!="/api/v1/colab/site" || r.target!=r.path)
            return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        if (!current || r.proxied || r.ambiguous || r.has_body) return deny;
        const auto gate=be::browser_gate(r,false);
        if (gate!=be::BrowserGate::local) {
            if (auto blocked=be::browser_rejection(gate)) return blocked;
            return deny;
        }
        std::shared_ptr<const Local> scope;
        try { scope=current(); } catch (...) { return deny; }
        if (!scope || !scope->authorized || scope->host!=r.host || scope->peer!="127.0.0.1") return deny;
        Local caller=*scope;
        caller.origin=r.origin;
        caller.fetch_site=r.fetch_site;
        auto result=reads.local(generation,caller,r.method,r.path,nullptr,[&] {
            Json state=nullptr;
            if (!unconfigured) throw std::runtime_error("unsupported settings");
            state=active_state(file,selected);
            // runner.ts: readiness starts false and cannot become true without an enabled site.
            return Json{{"enabled",false},{"ready",false},{"job",std::move(state)}};
        },selected ? &*selected : nullptr);
        auto body=lapilli::json::stringify(result.body);
        try { if (current()!=scope) return deny; } catch (...) { return deny; }
        return be::LocalResponse{result.status,"application/json",std::move(body)};
    };
    return options;
}
} // namespace excubitor::offline
