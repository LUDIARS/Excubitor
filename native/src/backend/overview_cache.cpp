// Domain: http-api
#include "backend/overview_cache.hpp"
#include <lapilli/json.hpp>
#include <algorithm>

namespace excubitor::backend {
namespace {
using lapilli::Json;
bool timestamp(const Json& v) { return v.is_number_integer() && v >= 0; }
bool text_or_null(const Json& v) { return v.is_string() || v.is_null(); }
bool state(const Json& v) { return v=="up" || v=="partial" || v=="down"; }

// Validate the entire wire shape before replacing the last good snapshot.
// model.ts groups by project but also retains project on the input rows.
bool component(const Json& c, const Json& code) {
    const bool project = c.contains("project");
    return c.is_object() && c.size()==(project ? 11u : 10u) && (!project || c.at("project")==code) &&
        c.at("code").is_string() && c.at("name").is_string() && state(c.at("state")) &&
        c.at("observed").is_boolean() && (c.at("checked_at").is_null() || timestamp(c.at("checked_at"))) &&
        text_or_null(c.at("version")) && (c.at("startup").is_null() || c.at("startup").is_boolean()) &&
        text_or_null(c.at("subdomain")) && text_or_null(c.at("frontend_url")) && c.at("disabled").is_boolean();
}

bool service(const Json& s) {
    if (!s.is_object() || s.size()!=7 || !s.at("code").is_string() || !s.at("name").is_string() ||
        !state(s.at("state")) || !s.at("observed").is_boolean() || !s.at("startup").is_boolean() ||
        !s.at("versions").is_array() || !s.at("components").is_array()) return false;
    for (const auto& version : s.at("versions")) if (!version.is_string()) return false;
    std::size_t active=0, up=0, observed=0;
    for (const auto& c : s.at("components")) {
        if (!component(c,s.at("code"))) return false;
        if (c.at("disabled")==true) continue;
        ++active;
        if (c.at("observed")==true) {
            ++observed;
            if (c.at("state")=="up") ++up;
        }
    }
    return s.at("observed")==bool(active && observed==active) &&
           s.at("state")==(!up ? "down" : up==active ? "up" : "partial");
}

bool site(const Json& s) {
    return s.is_object() && s.size()==7 && s.at("id").is_string() && s.at("name").is_string() &&
        s.at("local").is_boolean() && s.at("connected").is_boolean() && s.at("stale").is_boolean() &&
        (s.at("checked_at").is_null() || timestamp(s.at("checked_at"))) && s.at("services").is_array() &&
        std::all_of(s.at("services").begin(),s.at("services").end(),service);
}

bool valid(const Json& doc) {
    return doc.is_object() && doc.size()==3 && timestamp(doc.at("generated_at")) &&
        timestamp(doc.at("stale_after_ms")) && doc.at("sites").is_array() && !doc.at("sites").empty() &&
        std::all_of(doc.at("sites").begin(),doc.at("sites").end(),site) &&
        doc.at("sites").front().at("local")==true && doc.at("sites").front().at("id")=="local";
}
} // namespace

void OverviewCache::clear() {
    std::lock_guard lock(mutex_);
    ++generation_;
    snapshot_.clear();
}

std::uint64_t OverviewCache::generation() const {
    std::lock_guard lock(mutex_);
    return generation_;
}

bool OverviewCache::publish(std::uint64_t generation, int status, std::string_view body) {
    // Never keep serving a previous grant on an explicit authorization failure.
    if (status==401 || status==403) {
        std::lock_guard lock(mutex_);
        if (generation==generation_) snapshot_.clear();
        return false;
    }
    if (status!=200) return false;
    try {
        auto doc = lapilli::json::try_parse(body,{max_bytes,250000,24});
        if (!doc || !valid(*doc)) return false;
        auto next = lapilli::json::stringify(*doc);
        std::lock_guard lock(mutex_);
        if (generation!=generation_) return false;
        snapshot_.swap(next);
        return true;
    } catch (const Json::exception&) {
        // Missing or incompatible fields are a failed refresh.
        return false;
    }
}

LocalResponse OverviewCache::read() const {
    std::lock_guard lock(mutex_);
    LocalResponse response;
    if (snapshot_.empty()) {
        response.status = 503;
        response.body = R"({"error":"snapshot_pending"})";
    } else response.body = snapshot_;
    return response;
}
} // namespace excubitor::backend
