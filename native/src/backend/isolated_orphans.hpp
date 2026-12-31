// Domain: http-api
#pragma once
#include "backend/isolated_targets.hpp"
#include <chrono>

namespace excubitor::backend {
// Only completed report-only batches with an independently confirmed empty
// journal. No client, database, registry or worker handle can enter the GET.
struct OrphanObservation {
    std::string resource,owner,target,operation,job,expires,evaluated_at;
    bool terminal;
};
struct OrphanScopeResult {
    std::string target;
    bool failed;
    std::vector<OrphanObservation> observations;
};
struct OrphanBatch {
    std::string owner,completed_at;
    bool report_only,empty_journal;
    std::vector<OrphanScopeResult> scopes;
};
struct OrphanView {
    std::string owner;
    std::set<std::string> targets,resources;
    // A present grant with no completed batch represents report() === null.
    std::shared_ptr<const OrphanBatch> completed;
};
using CurrentOrphans=std::function<std::shared_ptr<const OrphanView>()>;

namespace orphan_detail {
inline bool instant(const std::string& s) {
    if (s.size()!=24) return false;
    constexpr std::string_view pattern="0000-00-00T00:00:00.000Z";
    for (std::size_t i=0;i<s.size();++i)
        if (pattern[i]=='0' ? (s[i]<'0' || s[i]>'9') : s[i]!=pattern[i]) return false;
    auto two=[&](int i){return static_cast<unsigned>(std::stoi(s.substr(i,2)));};
    using namespace std::chrono;
    const year_month_day date{year{std::stoi(s.substr(0,4))},month{two(5)},day{two(8)}};
    return date.ok() && two(11)<24 && two(14)<60 && two(17)<60;
}
inline bool operation_id(std::string_view s) {
    if (s.size()!=36) return false;
    for (std::size_t i=0;i<s.size();++i) {
        const bool separator=i==8 || i==13 || i==18 || i==23;
        if (separator ? s[i]!='-' : !((s[i]>='0' && s[i]<='9') || (s[i]>='a' && s[i]<='f'))) return false;
    }
    return true;
}
inline bool identifier(std::string_view s,bool job) {
    constexpr std::string_view first="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    return !s.empty() && s.size()<=(job?128u:64u) && first.find(s.front())!=first.npos &&
        s.find_first_not_of(job?"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-":
                                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==s.npos;
}
inline std::optional<Json> report(const OrphanView& view) {
    if (view.owner.empty()) return {};
    if (!view.completed) return Json{{"sweep",nullptr}};
    const auto& batch=*view.completed;
    if (batch.owner!=view.owner || !batch.report_only || !batch.empty_journal ||
        !instant(batch.completed_at) || batch.scopes.empty()) return {};
    std::set<std::string> seen;
    Json resources=Json::array();
    std::size_t errors=0,expired=0;
    for (const auto& scope:batch.scopes) {
        if (!identifier(scope.target,false) || !view.targets.contains(scope.target) ||
            !seen.insert(scope.target).second) return {};
        if (scope.failed) {
            if (!scope.observations.empty()) return {};
            ++errors;
            continue;
        }
        for (const auto& r:scope.observations) {
            if (!instant(r.evaluated_at) || r.evaluated_at>batch.completed_at) return {};
            if (r.owner!=view.owner || r.terminal || !operation_id(r.operation) || !identifier(r.job,true) ||
                !identifier(r.target,false) || !instant(r.expires) || r.expires>r.evaluated_at) continue;
            if (r.target!=scope.target || !view.resources.contains(r.resource)) return {};
            if (++expired<=100) resources.push_back(Json{{"resource_id",r.resource},{"target_id",r.target},
                {"expires_at",r.expires},{"action","reported"}});
        }
    }
    if (seen!=view.targets) return {};
    return Json{{"sweep",{{"completed_at",batch.completed_at},{"errors",errors},
                          {"expired",expired},{"resources",std::move(resources)}}}};
}
} // namespace orphan_detail

inline RelayOptions isolated_orphans(CurrentOrphans current) {
    return isolated_compute_read("/api/v1/aws-compute/orphans",std::move(current),orphan_detail::report);
}
} // namespace excubitor::backend
