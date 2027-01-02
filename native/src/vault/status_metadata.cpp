// Domain: secrets
#include "vault/status_metadata.hpp"
#include <lapilli/text.hpp>
#include "common/js_object.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace excubitor::vault {
using lapilli::Json;

ProjectResult read_status_projects(const CurrentProjects& current) {
    const ProjectResult denied{ProjectState::denied, std::nullopt};
    const ProjectResult unavailable{ProjectState::unavailable, std::nullopt};
    if (!current) return denied;
    try {
        const auto source = current();
        if (!source) return denied;
        const auto inventory = source->list();
        if (current() != source) return denied;
        if (!inventory) return unavailable;
        const auto valid = [](const std::string& text) {
            return !text.empty() && lapilli::text::sanitize_utf8(text) == text &&
                   lapilli::text::js_length(text) <= 128;
        };
        std::set<std::string> ids;
        for (const auto& project : *inventory) {
            if (!valid(project.id) || !valid(project.name) || !ids.insert(project.id).second)
                return unavailable;
        }
        auto rows = Json::array();
        for (const auto& project : *inventory) {
            if (current() != source) return denied;
            const auto doc = source->read(project.id);
            if (current() != source) return denied;
            if (!doc || doc->id != project.id) return unavailable;
            const auto view = project_metadata(doc->metadata);
            if (!view) return unavailable;
            rows.push_back(Json{{"id",project.id},{"name",project.name},
                                {"entries",view->at("entries")},{"bindings",view->at("bindings")}});
        }
        if (current() != source) return denied;
        return {ProjectState::ready, std::move(rows)};
    } catch (...) {
        // Never include provider diagnostics or return a partial inventory.
        return unavailable;
    }
}
namespace {
bool supported(const std::string& text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return c >= 32 && c <= 126;
    });
}
}

std::optional<lapilli::Json> project_metadata(const StatusMetadata& source) {
    // used_by uses JS default sort; entry and cache names use localeCompare.
    std::map<std::string, std::set<std::string>> users;
    for (const auto& entry : source.entries) {
        if (!supported(entry.name) || !std::isfinite(entry.updated_at) ||
            (entry.visibility != Visibility::secret && entry.visibility != Visibility::shared) ||
            !users.try_emplace(entry.name).second) return std::nullopt;
    }
    const auto presence = [&](const NameGroups& groups, Json& result) {
        for (const auto& [code, names] : groups) {
            if (!supported(code) || result.contains(code)) return false;
            auto rows = Json::array();
            for (const auto& name : names) {
                if (!supported(name)) return false;
                const auto it = users.find(name);
                if (it != users.end()) it->second.insert(code);
                rows.push_back(Json{{"name",name},{"present",it != users.end()}});
            }
            result[code] = std::move(rows);
        }
        js::order_keys(result);
        return true;
    };
    auto bindings = Json::object();
    auto overrides = Json::object();
    if (!presence(source.bindings, bindings) || !presence(source.overrides, overrides)) return std::nullopt;

    auto sorted = source.entries;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return js::locale_compare(a.name, b.name) < 0;
    });
    auto entries = Json::array();
    for (const auto& entry : sorted) {
        entries.push_back(Json{{"name",entry.name},{"updated_at",entry.updated_at},
            {"used_by",users.at(entry.name)},{"visibility",entry.visibility == Visibility::shared ? "shared" : "secret"}});
    }
    auto cached = source.cached_services;
    std::set<std::string> seen;
    for (const auto& [code, at] : cached)
        if (!supported(code) || !std::isfinite(at) || !seen.insert(code).second) return std::nullopt;
    std::stable_sort(cached.begin(), cached.end(), [](const auto& a, const auto& b) {
        return js::locale_compare(a.first, b.first) < 0;
    });
    auto services = Json::array();
    for (const auto& [code, at] : cached)
        services.push_back(Json{{"code",code},{"fetched_at",at}});

    Json result = Json::object();
    result["entries"] = std::move(entries);
    result["bindings"] = std::move(bindings);
    result["overrides"] = std::move(overrides);
    result["cached_services"] = std::move(services);
    return result;
}

BindingState audit_binding(const BindingNames& shared, const std::vector<ProjectBinding>& projects) {
    // Reduce only bound names. Repeated bindings are harmless, duplicate
    // registrations would make the normalized input ambiguous.
    std::map<std::string, bool> presence;
    const auto apply = [&](const BindingNames& doc) {
        std::set<std::string> registered;
        for (const auto& name : doc.registered)
            if (!supported(name) || !registered.insert(name).second) return false;
        for (const auto& name : doc.bound) {
            if (!supported(name)) return false;
            presence[name] = registered.contains(name);
        }
        return true;
    };
    if (!apply(shared)) return BindingState::indeterminate;
    std::set<std::string> ids;
    std::size_t owners = 0;
    for (const auto& [id, document] : projects) {
        if (!supported(id) || id.size() > 128 || !ids.insert(id).second ||
            !document || !apply(*document)) return BindingState::indeterminate;
        if (!document->bound.empty()) ++owners;
    }
    if (owners > 1) return BindingState::conflict;
    if (presence.empty()) return BindingState::unbound;
    for (const auto& item : presence)
        if (!item.second) return BindingState::missing;
    return BindingState::present;
}
}
