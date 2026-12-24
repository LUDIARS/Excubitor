// Domain: intrusion
// @spec Security defense and daily reporting
#include "security_defense/baseline.hpp"

#include "common/json_fields.hpp"

#include <lapilli/crypto.hpp>

#include <algorithm>

namespace excubitor::security_defense {
namespace {

constexpr long long kApprovalMs = 600000;

} // namespace

void Baseline::observe(std::vector<Fingerprint> entries, bool complete, long long at) {
    std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.asset < b.asset; });
    Json rows = Json::array();
    for (const Fingerprint& entry : entries) {
        Json row = Json::object();
        row["asset"] = entry.asset;
        if (entry.path) row["localPath"] = *entry.path;
        row["hash"] = entry.hash;
        rows.push_back(std::move(row));
    }
    Json candidate = Json::object();
    candidate["entries"] = rows;
    candidate["complete"] = complete;
    candidate["at"] = at;
    candidate["digest"] = lapilli::crypto::sha256_hex(lapilli::json::stringify(rows));
    {
        std::lock_guard lock(mutex_);
        candidate_ = std::move(candidate);
    }
    const auto approved = store_.state("baseline");
    if (!approved) {
        store_.coverage(at, "baseline", "unapproved");
        return;
    }
    const Json before = lapilli::json::parse(*approved);
    std::vector<std::pair<std::string, std::string>> gone;
    for (const Json& row : fields::list(before, "entries")) gone.emplace_back(fields::text_or_empty(row, "asset"), fields::text_or_empty(row, "hash"));
    for (const Fingerprint& entry : entries) {
        const auto old = std::find_if(gone.begin(), gone.end(), [&entry](const auto& row) { return row.first == entry.asset; });
        if (old == gone.end()) store_.finding(at, "environment_added", entry.asset);
        else if (old->second != entry.hash) store_.finding(at, "environment_changed", entry.asset);
        if (old != gone.end()) gone.erase(old);
    }
    if (complete) {
        for (const auto& [asset, hash] : gone) store_.finding(at, "environment_removed", asset);
    }
    store_.coverage(at, "baseline", complete ? "healthy" : "incomplete");
}

Json Baseline::candidate() const {
    std::lock_guard lock(mutex_);
    return candidate_;
}

Json Baseline::status() {
    const Json now = candidate();
    Json out = Json::object();
    out["approved"] = store_.state("baseline").has_value();
    out["candidate"] = nullptr;
    if (!now.is_null()) {
        out["candidate"] = Json::object();
        for (const char* key : {"digest", "complete", "at"}) out["candidate"][key] = now[key];
    }
    out["entries"] = fields::list(now, "entries").size();
    return out;
}

bool Baseline::approve(const std::string& digest, const std::string& note, long long now) {
    const Json candidate = this->candidate();
    const auto at = static_cast<long long>(fields::number(candidate, "at").value_or(0));
    if (!fields::is_true(candidate, "complete") || fields::text_or_empty(candidate, "digest") != digest || now - at > kApprovalMs || now < at) return false;
    store_.set_state("baseline", lapilli::json::stringify(candidate));
    Json approval = Json::object();
    approval["digest"] = digest;
    approval["at"] = now;
    approval["note"] = note;
    store_.set_state("baseline_approval", lapilli::json::stringify(approval));
    store_.finding(now, "baseline_approved", digest);
    return true;
}

} // namespace excubitor::security_defense
