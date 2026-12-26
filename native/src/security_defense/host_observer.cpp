// Domain: intrusion
#include "security_defense/host_observer.hpp"

#include "common/json_fields.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <set>

namespace excubitor::security_defense {
namespace {

constexpr long long kTogetherMs = 600000;
constexpr std::size_t kMostActors = 10000;
constexpr std::size_t kMostDestinations = 10000;

bool is_country(const std::string& text) {
    return text.size() == 2 && std::all_of(text.begin(), text.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

} // namespace

std::string safe_name(const std::string& text) {
    std::string out;
    for (const char16_t unit : lapilli::text::to_utf16(text)) {
        const bool kept = (unit >= u'a' && unit <= u'z') || (unit >= u'A' && unit <= u'Z') || (unit >= u'0' && unit <= u'9') || unit == u'_' || unit == u'.' || unit == u'-';
        out += kept ? static_cast<char>(unit) : '_';
        if (out.size() == 64) break;
    }
    return out;
}

HostObserver::HostObserver(DefenseStore& store, Baseline& baseline, HostSources sources, long long now)
    : store_(store), baseline_(baseline), sources_(std::move(sources)), last_host_(now - 300000) {
    store_.coverage(now, "host_history", "startup_gap");
}

void HostObserver::sample(long long now) {
    FileInventory files = sources_.files();
    HostObservation host = sources_.host(last_host_);
    if (host.state == "healthy") last_host_ = now;
    store_.coverage(now, "ssh", host.state);
    store_.coverage(now, "files", files.errors == 0 ? "healthy" : "incomplete");
    store_.coverage(now, "host_inventory", host.inventory_state);
    for (const AuthSignal& signal : host.auth) {
        if (signal.at <= now) sign_in(signal);
    }
    std::vector<Fingerprint> entries = std::move(files.entries);
    entries.insert(entries.end(), host.entries.begin(), host.entries.end());
    baseline_.observe(std::move(entries), files.errors == 0 && host.inventory_state == "healthy", now);
    look_at_processes(now);
    look_at_network(now);
    store_.coverage(now, "cf_edge", "not_collected");
    store_.coverage(now, "other_hosts", "not_collected");
}

void HostObserver::sign_in(const AuthSignal& signal) {
    store_.finding(signal.at, signal.kind, signal.actor);
    const auto old = failures_.find(signal.actor);
    const bool known = old != failures_.end();
    const bool recent = known && signal.at - old->second.at <= kTogetherMs;
    const int before = recent ? old->second.count : 0;
    if (signal.kind == "ssh_success") {
        if (before >= 5) store_.finding(signal.at, "ssh_success_after_failures", signal.actor);
        if (known) failures_.erase(old);
        return;
    }
    std::erase_if(failures_, [&signal](const auto& entry) { return signal.at - entry.second.at > kTogetherMs; });
    if (failures_.size() < kMostActors || known) failures_[signal.actor] = {before + 1, signal.at};
    else store_.coverage(signal.at, "auth_correlation", "capacity");
}

void HostObserver::look_at_processes(long long now) {
    const auto snapshot = sources_.processes();
    store_.coverage(now, "processes", snapshot ? "healthy" : "stale_or_missing");
    if (!snapshot) return;
    std::set<std::string> names;
    for (const auto& process : snapshot->processes) names.insert(safe_name(process.name.value_or("unknown")));
    if (const auto stored = store_.state("process_names")) {
        const auto before = lapilli::json::parse(*stored).get<std::set<std::string>>();
        for (const std::string& name : names) {
            if (!before.contains(name)) store_.finding(now, "new_process_name", name);
        }
    } else {
        store_.coverage(now, "process_history", "first_observation");
    }
    store_.set_state("process_names", lapilli::json::stringify(Json(names)));
}

void HostObserver::look_at_network(long long now) {
    const auto snapshot = sources_.network();
    if (!snapshot) {
        store_.coverage(now, "tshark", "unavailable");
        return;
    }
    const auto word = [](const std::string& state) { return state == "running" ? std::string("healthy") : state; };
    store_.coverage(now, "tshark", word(snapshot->status.state));
    store_.coverage(now, "network_process_attribution", word(snapshot->attribution.state));
    if (snapshot->status.state != "running") return;
    const auto stored = store_.state("network_packets");
    if (!stored) store_.coverage(now, "tshark_history", "first_observation");
    std::map<std::string, long long> before;
    if (stored) {
        for (const Json& row : lapilli::json::parse(*stored)) before[row.at(0).get<std::string>()] = row.at(1).get<long long>();
    }
    Json next = Json::array();
    for (const auto& found : snapshot->destinations) {
        if (next.size() >= kMostDestinations) break;
        const std::string key = lapilli::crypto::sha256_hex(found.destination.remote);
        const long long packets = found.destination.packets;
        const auto old = before.find(key);
        const long long previous = old == before.end() ? 0 : old->second;
        Json row = Json::array();
        row.push_back(key);
        row.push_back(packets);
        next.push_back(std::move(row));
        // A smaller number is a new count.
        const long long added = !stored ? 0 : packets >= previous ? packets - previous : packets;
        if (added != 0) note_destination(now, found, added);
    }
    if (snapshot->destinations.size() > kMostDestinations) store_.coverage(now, "tshark", "capacity");
    store_.set_state("network_packets", lapilli::json::stringify(next));
}

void HostObserver::note_destination(long long now, const netwatch::AssessedDestination& found, long long packets) {
    const netwatch::Destination& destination = found.destination;
    if (const auto evidence = network_evidence(found)) store_.network(now, *evidence);
    const std::string country = destination.country.value_or("");
    store_.metric(now, "network_country_" + (is_country(country) ? country : "unknown"), packets);
    store_.metric(now, "network_observed_packets", packets);
    if (destination.owners.empty()) store_.metric(now, "network_unattributed_packets", packets);
    for (std::size_t i = 0; i < destination.owners.size() && i < 8; ++i) {
        const auto& owner = destination.owners[i];
        store_.metric(now, "network_owner_" + safe_name(owner.service ? *owner.service : owner.name.value_or("unknown")), packets);
    }
    for (std::size_t i = 0; i < destination.ports.size() && i < 8; ++i) store_.metric(now, "network_port_" + std::to_string(destination.ports[i]), packets);
    for (const std::string& reason : found.reasons) store_.finding(now, "network_" + reason, destination.remote);
}

} // namespace excubitor::security_defense
