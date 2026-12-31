// Domain: http-api
#pragma once
#include "backend/backup_stamp.hpp"
#include <set>

#include <chrono>
#include <optional>
#include <string_view>

namespace excubitor::backup_schedule {
using Local = std::chrono::local_time<std::chrono::milliseconds>;
struct Decision {
    Local slot;
    bool due;
};
constexpr bool sweep(int minute) { return 60<=minute && minute<180; }

// Input is already resolved local civil time. Do not use ambiguous times
// across offset changes without first resolving the slot in the host zone.
inline std::optional<Decision> evaluate(Local now, std::string_view schedule,
                                       std::optional<Local> last_start) {
    using namespace std::chrono;
    if (schedule.empty()) schedule="03:30";
    if (schedule.size()!=5 || schedule[2]!=':' ||
        schedule.substr(0,2).find_first_not_of("0123456789")!=schedule.npos ||
        schedule.substr(3).find_first_not_of("0123456789")!=schedule.npos) return {};
    const int hour=10*(schedule[0]-'0')+schedule[1]-'0';
    const int minute=10*(schedule[3]-'0')+schedule[4]-'0';
    const int at=60*hour+minute;
    if (hour>23 || minute>59 || sweep(at)) return {};
    const auto day=floor<days>(now);
    auto slot=day+minutes(at);
    if (slot>now) slot-=days(1);
    const bool blocked=sweep(static_cast<int>(duration_cast<minutes>(now-day).count()));
    // A failed run counts too. Missing history is distinct from a read failure.
    return Decision{slot,!blocked && (!last_start || *last_start<slot)};
}

inline bool expired_at(std::chrono::sys_time<std::chrono::milliseconds> now,
                       std::chrono::sys_seconds at,int retention_days) {
    return std::chrono::floor<std::chrono::days>(now-at).count()>=retention_days;
}

struct GenerationPlan {
    Decision schedule;
    std::set<std::string> expired;
};

// Read-only planning for a known fixed offset. The inventory includes failed
// and incomplete generations. Never infer a fresh installation on read error.
inline std::optional<GenerationPlan> plan(
        std::chrono::sys_time<std::chrono::milliseconds> now,std::chrono::minutes offset,
        std::string_view schedule,int retention_days,
        const std::optional<std::set<std::string>>& generations) {
    using namespace std::chrono;
    if (!generations || retention_days<=0 || offset<=-days(1) || offset>=days(1)) return {};
    const auto local=[&](auto time) { return Local{time.time_since_epoch()+offset}; };
    std::optional<Local> latest;
    std::set<std::string> expired;
    try {
        for (const auto& name:*generations) {
            const auto at=parse_stamp(name);
            if (!at) continue;
            if (!latest || local(*at)>*latest) latest=local(*at);
            if (expired_at(now,*at,retention_days)) expired.insert(name);
        }
    } catch (const std::runtime_error&) { return {}; }
    const auto decision=evaluate(local(now),schedule,latest);
    if (!decision) return {};
    return GenerationPlan{*decision,std::move(expired)};
}
} // namespace excubitor::backup_schedule
