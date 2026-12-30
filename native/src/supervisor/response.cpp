// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "supervisor/response.hpp"

#include "lapilli/text.hpp"

#include <vector>

namespace excubitor::supervisor {
namespace {

bool is_high_surrogate(char16_t unit) { return unit >= 0xD800 && unit <= 0xDBFF; }
bool is_low_surrogate(char16_t unit) { return unit >= 0xDC00 && unit <= 0xDFFF; }

/** UTF-8 bytes JSON.stringify writes for one UTF-16 unit (pairs count 2 + 2). */
std::size_t encoded_bytes(const std::u16string& units, std::size_t index) {
    const char16_t unit = units[index];
    if (unit == u'"' || unit == u'\\' || unit == u'\b' || unit == u'\f' || unit == u'\n' || unit == u'\r' ||
        unit == u'\t') {
        return 2;
    }
    if (unit < 0x20) return 6;
    if (unit < 0x80) return 1;
    if (unit < 0x800) return 2;
    if (is_high_surrogate(unit)) {
        return index + 1 < units.size() && is_low_surrogate(units[index + 1]) ? 2 : 6;
    }
    if (is_low_surrogate(unit)) {
        return index > 0 && is_high_surrogate(units[index - 1]) ? 2 : 6;
    }
    return 3;
}

} // namespace

Truncated truncate_json_string(std::string_view value, std::size_t max_encoded_bytes) {
    const std::u16string units = lapilli::text::to_utf16(value);
    // prefix[i] = encoded size of the first i units; a pair split at i costs 6 for its lone half.
    std::vector<std::size_t> prefix(units.size() + 1, 2);
    for (std::size_t i = 0; i < units.size(); ++i) prefix[i + 1] = prefix[i] + encoded_bytes(units, i);
    if (prefix.back() <= max_encoded_bytes) return {std::string(value), false};
    auto fits = [&](std::size_t length) {
        std::size_t size = prefix[length];
        if (length > 0 && is_high_surrogate(units[length - 1]) && length < units.size() &&
            is_low_surrogate(units[length])) {
            size += 4;  // the high half is now alone: \udXXX (6) instead of 2
        }
        return size <= max_encoded_bytes;
    };
    std::size_t low = 0;
    std::size_t high = units.size();
    while (low < high) {
        const std::size_t middle = (low + high + 1) / 2;
        if (fits(middle)) low = middle;
        else high = middle - 1;
    }
    std::u16string bounded = units.substr(0, low);
    if (!bounded.empty() && is_high_surrogate(bounded.back())) bounded.pop_back();
    return {lapilli::text::to_utf8(bounded), true};
}

Json failed_response(const std::string& operation_id, const std::string& code, const std::string& message,
                     const std::optional<Json>& payload) {
    std::string bounded = truncate_json_string(message, kErrorJsonBytes).value;
    Json response = Json::object();
    response["protocol_version"] = 1;
    response["operation_id"] = operation_id;
    response["ok"] = false;
    response["state"] = "failed";
    if (payload) response["payload"] = *payload;
    response["error"] = Json{{"code", code}, {"message", bounded.empty() ? "local-control operation failed" : bounded}};
    return response;
}

Json completed_response(const std::string& operation_id, const Json& payload) {
    Json response = Json::object();
    response["protocol_version"] = 1;
    response["operation_id"] = operation_id;
    response["ok"] = true;
    response["state"] = "completed";
    response["payload"] = payload;
    return response;
}

Json units_line(const std::string& operation_id, const Json& units) {
    return Json{{"protocol_version", 2}, {"operation_id", operation_id}, {"state", "running"}, {"units", units}};
}

Json accepted_response(const std::string& operation_id, const std::string& target_key) {
    Json response = Json::object();
    response["protocol_version"] = 1;
    response["operation_id"] = operation_id;
    response["ok"] = true;
    response["state"] = "accepted";
    response["payload"] = Json{{"kind", "accepted"}, {"deferred", true}, {"target_key", target_key}};
    return response;
}

} // namespace excubitor::supervisor
