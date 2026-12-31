// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/native_local.hpp"
#include "db/sqlite.hpp"

namespace excubitor::backend::task_action {
constexpr std::string_view prefix="/api/v1/error-tasks/";
inline bool matches(const LocalRequest& r) {
    return r.method=="POST" && r.path.starts_with(prefix) &&
        (r.path.ends_with("/auto-fix") || r.path.ends_with("/investigate"));
}

enum class Decision { missing, detached, absent, disabled, eligible, unavailable };

// src/index.ts resolveTaskAndService. No prompt, excerpt, actor, working
// directory or command may leave this read-only boundary.
inline Decision resolve(const std::string& file,const lapilli::Json& catalog,const std::string& id) {
    try {
        db::Database db(file,db::Database::Mode::read_only);
        db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
        const auto rows=db.all(R"SQL(SELECT s.code FROM error_tasks et
            LEFT JOIN service_instances si ON si.id=et.service_instance_id
            LEFT JOIN services s ON s.id=si.service_id WHERE et.id=?1 LIMIT 2)SQL",{id});
        if (rows.empty()) return Decision::missing;
        if (rows.size()!=1) return Decision::unavailable;
        const auto& value=rows.front().at(0);
        if (std::holds_alternative<std::monostate>(value)) return Decision::detached;
        const auto& code=std::get<std::string>(value);
        if (code.empty()) return Decision::detached;
        const auto& services=catalog.at("services");
        if (!services.is_array()) return Decision::unavailable;
        const lapilli::Json* match=nullptr;
        for (const auto& svc:services) {
            if (svc.at("code")!=code) continue;
            if (match) return Decision::unavailable;
            match=&svc;
        }
        if (!match) return Decision::absent;
        if (!match->contains("auto_fix")) return Decision::disabled;
        const auto& policy=match->at("auto_fix");
        if (!policy.is_object()) return Decision::unavailable;
        if (!policy.contains("enabled")) return Decision::disabled;
        return policy.at("enabled").get<bool>()?Decision::eligible:Decision::disabled;
    } catch (const std::exception&) { return Decision::unavailable; }
}

inline LocalResponse check(const LocalRequest& r,const std::string& file,const lapilli::Json& catalog) {
    if (!matches(r) || !r.verified_loopback || r.proxied || r.ambiguous ||
        browser_gate(r,false)!=BrowserGate::local || r.has_body || r.target!=r.path)
        return local_error(403,"forbidden");
    const auto end=r.path.rfind('/');
    if (end<=prefix.size()) return local_error(400,"invalid_id");
    const auto id=r.path.substr(prefix.size(),end-prefix.size());
    if (id.size()>128 || id=="." || id==".." ||
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")!=id.npos)
        return local_error(400,"invalid_id");
    switch (resolve(file,catalog,id)) {
        case Decision::missing: return local_error(404,"not_found");
        case Decision::detached: return local_error(400,"no_service");
        case Decision::absent: return local_error(400,"service_not_in_catalog");
        case Decision::disabled: return local_error(400,"auto_fix_disabled");
        case Decision::eligible: return local_error(501,"runner_unavailable");
        default: return local_error(503,"task_unavailable");
    }
}
}
