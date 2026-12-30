// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
#include "common/iso_datetime.hpp"
#include "common/number_text.hpp"

#include <chrono>
#include <regex>

namespace excubitor {

std::optional<long long> parse_iso_datetime(const std::string& text) {
    static const std::regex kPattern(R"(^(\d{4})-(\d\d)-(\d\d)T([01]\d|2[0-3]):([0-5]\d)(?::([0-5]\d)(?:\.(\d+))?)?Z$)");
    std::smatch part;
    if (text.size() > 64 || !std::regex_match(text, part, kPattern)) return std::nullopt;
    const auto number = [&part](std::size_t i) { return part[i].matched ? require_integer<int>(part[i].str()) : 0; };
    using namespace std::chrono;
    const year_month_day day{year(number(1)), month(static_cast<unsigned>(number(2))), std::chrono::day(static_cast<unsigned>(number(3)))};
    if (!day.ok()) return std::nullopt;
    const std::string digits = (part[7].str() + "000").substr(0, 3);
    const auto time = sys_days(day) + hours(number(4)) + minutes(number(5)) + seconds(number(6)) + milliseconds(require_integer<int>(digits));
    return duration_cast<milliseconds>(time.time_since_epoch()).count();
}

bool is_iso_datetime(const std::string& text) { return parse_iso_datetime(text).has_value(); }

} // namespace excubitor
