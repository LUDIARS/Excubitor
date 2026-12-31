// Domain: startup-preflight
// GET /api/v1/preflight?codes=a,b&external=true: the startup preflight over loopback, one at a time.
// The gaps are the answer (200); an error status means that nothing was checked.
// Thread-safety: thread-safe (every connection has a thread of its own; `busy` admits one check)
// @spec spec/interface/preflight.md
#pragma once

#include "backend/browser_guard.hpp"
#include "backend/native_local.hpp"
#include "preflight/preflight.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <atomic>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace excubitor::backend {

inline constexpr std::string_view kPreflightPath = "/api/v1/preflight";

/** nullopt for an unknown or repeated parameter, or a value out of range. */
inline std::optional<preflight::Request> parse_preflight_query(std::string_view target) {
    preflight::Request out;
    const auto start = target.find('?');
    if (start == std::string_view::npos) return out;
    if (target.size() > 16384) return std::nullopt;
    std::set<std::string> seen;
    for (const auto& [name, value] : lapilli::url::parse_query(target.substr(start))) {
        if (!seen.insert(name).second) return std::nullopt;
        if (name == "external") {
            if (value != "true" && value != "false") return std::nullopt;
            out.external = value == "true";
        } else if (name == "codes") {
            out.codes = lapilli::text::js_split(value, ",");
        } else {
            return std::nullopt;
        }
    }
    const bool valid = out.codes.size() <= preflight::kMaxCodes && std::ranges::all_of(out.codes, preflight::is_valid_code);
    return valid ? std::optional<preflight::Request>(std::move(out)) : std::nullopt;
}

/** `busy` is the single-flight mark every connection shares. */
inline LocalResponse serve_preflight(const LocalRequest& r, std::atomic<bool>& busy,
                                     const std::function<preflight::Report(const preflight::Request&)>& run) {
    if (r.proxied || r.ambiguous || !r.verified_loopback || r.has_body) return local_error(403, "forbidden");
    if (auto denied = browser_rejection(browser_gate(r, false))) return *denied;
    const auto request = parse_preflight_query(r.target);
    if (!request) return local_error(400, "INVALID_PREFLIGHT_QUERY");
    if (busy.exchange(true)) return local_error(409, "PREFLIGHT_BUSY");
    struct Release {
        std::atomic<bool>& mark;
        ~Release() { mark = false; }
    } release{busy};
    try {
        return {200, "application/json", lapilli::json::stringify(preflight::to_json(run(*request)))};
    } catch (const std::exception&) {
        return local_error(503, "PREFLIGHT_UNAVAILABLE");
    }
}

} // namespace excubitor::backend
