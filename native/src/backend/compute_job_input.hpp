// Domain: http-api
#pragma once
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>
#include <algorithm>
#include <chrono>
#include <optional>
#include <string_view>

namespace excubitor::backend {
namespace job_input_detail {
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool upper(char c) { return c >= 'A' && c <= 'Z'; }
inline bool alnum(char c) { return upper(c) || digit(c) || (c >= 'a' && c <= 'z'); }

inline bool id(std::string_view s, bool job) {
    return !s.empty() && s.size() <= (job ? 128u : 64u) && alnum(s.front()) &&
        std::ranges::all_of(s, [job](char c) {
            return alnum(c) || c == '_' || c == '-' || (job && (c == '.' || c == ':'));
        });
}

inline bool input(std::string_view key, const lapilli::Json& value) {
    if (key.empty() || key.size() > 64 || !upper(key.front()) || !value.is_string()) return false;
    if (!std::ranges::all_of(key, [](char c) { return upper(c) || digit(c) || c == '_'; })) return false;
    const auto& s = value.get_ref<const std::string&>();
    return s.size() <= 512 * 3 && s.find('\0') == std::string::npos &&
           lapilli::text::is_valid_utf8(s) && lapilli::text::js_length(s) <= 512;
}

// Zod datetime(offset:true) plus finite Date.parse. No clock or future check.
inline bool deadline(std::string_view s, std::int64_t* epoch=nullptr) {
    auto take = [&](char c) {
        if (!s.starts_with(c)) return false;
        s.remove_prefix(1);
        return true;
    };
    auto pair = [&](int max) -> std::optional<unsigned> {
        if (s.size() < 2 || !digit(s[0]) || !digit(s[1])) return {};
        const int n = (s[0] - '0') * 10 + (s[1] - '0');
        if (n > max) return {};
        s.remove_prefix(2);
        return static_cast<unsigned>(n);
    };
    const auto century = pair(99);
    const auto year = pair(99);
    if (!century || !year || !take('-')) return false;
    const auto month = pair(12);
    if (!month || !take('-')) return false;
    const auto day = pair(31);
    if (!day) return false;
    const auto y = std::chrono::year(static_cast<int>(*century * 100 + *year));
    const auto date=y / *month / *day;
    if (!date.ok() || !take('T')) return false;
    auto hour=pair(23);
    if (!hour || !take(':')) return false;
    auto minute=pair(59);
    if (!minute) return false;
    unsigned seconds=0,ms=0;
    if (take(':')) {
        auto second=pair(59);
        if (!second) return false;
        seconds=*second;
        if (take('.')) {
            if (s.empty() || !digit(s.front())) return false;
            unsigned factor=100;
            while (!s.empty() && digit(s.front())) {
                ms+=static_cast<unsigned>(s.front()-'0')*factor;
                factor/=10;
                s.remove_prefix(1);
            }
        }
    }
    int offset=0;
    if (s!="Z") {
        const bool negative=take('-');
        if (!negative && !take('+')) return false;
        auto h=pair(23);
        take(':');
        auto m=pair(59);
        if (!h || !m || !s.empty()) return false;
        offset=(negative?-1:1)*static_cast<int>(*h*60+*m);
    }
    if (epoch) {
        namespace ch=std::chrono;
        const auto at=ch::sys_days(date)+ch::hours(*hour)+ch::minutes(*minute)-
                      ch::minutes(offset)+ch::seconds(seconds)+ch::milliseconds(ms);
        *epoch=at.time_since_epoch().count();
    }
    return true;
}
} // namespace job_input_detail

// Only the decoded JSON schema. Success conveys no authorization or reservation.
[[nodiscard]] inline std::optional<lapilli::Json> parse_compute_job_input(const lapilli::Json& body) {
    using namespace job_input_detail;
    if (!body.is_object() || body.size() != (body.contains("inputs") ? 5u : 4u)) return {};
    for (const auto* key : {"target_id", "job_id", "runner", "deadline"}) {
        const auto field = body.find(key);
        if (field == body.end() || !field->is_string()) return {};
        const auto& s = field->get_ref<const std::string&>();
        const std::string_view name(key);
        if (name == "deadline" ? !deadline(s) : !id(s, name == "job_id")) return {};
    }
    if (const auto inputs = body.find("inputs"); inputs != body.end()) {
        if (!inputs->is_object() || inputs->size() > 16) return {};
        for (const auto& [key, value] : inputs->items())
            if (!input(key, value)) return {};
    }
    auto result = body;
    if (!result.contains("inputs")) result["inputs"] = lapilli::Json::object();
    return result;
}
} // namespace excubitor::backend
