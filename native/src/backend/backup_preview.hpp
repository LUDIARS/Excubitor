// Domain: http-api
#pragma once
#include "backend/backup_selection.hpp"
#include "backend/backup_schedule.hpp"
#include <variant>

namespace excubitor::backup_selection {
struct Expiry {
    int days;
    std::size_t total;
    std::set<std::string> candidates;
};
using Inspection=std::variant<Selection,Expiry>;

// The caller supplies the same authorized snapshot as the inventory endpoint.
// Never infer the existence or age of restored databases from these filenames.
inline std::optional<Expiry> preview(const lapilli::Json& snapshot,
                                    std::chrono::sys_time<std::chrono::milliseconds> now) {
    try {
        const auto& policy=snapshot.at("retention");
        const auto& days=policy.at("generationDays");
        const auto& rows=snapshot.at("generations");
        if (policy.at("ok")!=true || !days.is_number_unsigned() || days==0 ||
            days.get<std::uint64_t>()>2147483647 || !rows.is_array()) return {};
        Expiry result{days.get<int>(),rows.size(),{}};
        std::set<std::string> seen;
        for (const auto& row:rows) {
            const auto stamp=row.at("stamp").get<std::string>();
            const auto at=backup_schedule::parse_stamp(stamp);
            if (!at || !seen.insert(stamp).second) return {};
            if (backup_schedule::expired_at(now,*at,result.days)) result.candidates.insert(stamp);
        }
        return result;
    } catch (const std::exception&) { return {}; }
}
}
