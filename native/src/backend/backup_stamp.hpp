// Domain: http-api
#pragma once
#include <chrono>
#include <optional>
#include <string>
#include <stdexcept>

namespace excubitor::backup_schedule {
inline std::optional<std::chrono::sys_seconds> parse_stamp(const std::string& s) {
    if (s.size()!=16 || s[8]!='T' || s[15]!='Z') return {};
    const auto digits=s.substr(0,8)+s.substr(9,6);
    if (digits.find_first_not_of("0123456789")!=digits.npos) return {};
    const auto number=[&](int pos){return static_cast<unsigned>(std::stoi(s.substr(pos,2)));};
    using namespace std::chrono;
    const year_month_day date{year{std::stoi(s.substr(0,4))},month{number(4)},day{number(6)}};
    if (!date.ok() || number(9)>23 || number(11)>59 || number(13)>59)
        throw std::runtime_error("unsupported stamp");
    return sys_days(date)+hours(number(9))+minutes(number(11))+seconds(number(13));
}
} // namespace excubitor::backup_schedule
