// Domain: federation
#include "federation/health_payload.hpp"

#include "backend/project_view.hpp"
#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "supervisor/launch.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

namespace excubitor::federation {
namespace {

long long positive(const Json& object, const char* key, long long fallback) {
    const auto value = fields::number(object, key);
    return value ? static_cast<long long>(*value) : fallback;
}

bool has_text(const Json& service, const char* key) { return !fields::text_or_empty(service, key).empty(); }

/** The row's column when it holds one of `known`; throws otherwise. */
std::string one_of(const Json& row, const char* key, const std::set<std::string>& known) {
    const std::string value = fields::text_or_empty(row, key);
    if (!known.contains(value)) throw std::runtime_error(std::string("federation_operations.") + key + ": unknown value");
    return value;
}

Json column(const Json& row, const char* key) { return row.contains(key) ? row[key] : Json(nullptr); }

Json host_sample(db::Database& database) {
    const Json rows = database.objects(
        "SELECT rss_bytes, cpu_pct, detail, sampled_at FROM memory_samples WHERE target_kind = 'host' ORDER BY sampled_at DESC LIMIT 1");
    if (rows.empty()) return nullptr;
    Json out = Json::object();
    out["used_mem_bytes"] = rows[0]["rss_bytes"];
    out["cpu_pct"] = rows[0]["cpu_pct"];
    out["sampled_at"] = rows[0]["sampled_at"];
    const auto detail = lapilli::json::try_parse(fields::text_or_empty(rows[0], "detail"));
    if (detail && detail->is_object()) {
        for (const auto& [key, value] : detail->items()) out[key] = value;
    }
    return out;
}

/** The services started by themselves after a boot. */
std::set<std::string> startup_codes(db::Database& database, const Json& services) {
    const auto profile = supervisor::read_launch_profile(database);
    std::set<std::string> codes;
    if (profile.configured) {
        if (profile.auto_launch) codes.insert(profile.selection.begin(), profile.selection.end());
        return codes;
    }
    for (const Json& service : services) {
        if (fields::is_true(service, "autostart")) codes.insert(fields::text_or_empty(service, "code"));
    }
    return codes;
}

Json service_health(const monitor::HealthRound* round, const std::string& code) {
    const monitor::ServiceHealth* known = nullptr;
    if (round != nullptr) {
        const auto found = round->results.find(code);
        if (found != round->results.end()) known = &found->second;
    }
    Json out = Json::object();
    out["state"] = known == nullptr ? "unknown" : known->reason == "not_configured" ? "unmonitored" : known->ok ? "up" : "down";
    out["reason"] = known == nullptr ? Json(nullptr) : Json(known->reason);
    out["detail"] = known == nullptr ? Json(nullptr) : fields::or_null(known->detail);
    out["checked_at"] = known == nullptr ? Json(nullptr) : Json(round->completed_at);
    out["reported_version"] = known == nullptr ? Json(nullptr) : fields::or_null(known->reported_version);
    return out;
}

Json node_info(const HealthPayloadDeps& deps, db::Database& database, const Json& coverage, std::size_t catalog_total) {
    const auto counts = database.all("SELECT COUNT(*), COALESCE(SUM(CASE WHEN enabled = 1 THEN 1 ELSE 0 END), 0) FROM remote_peers");
    const auto covered = [&coverage](bool managed_only) {
        return std::count_if(coverage.begin(), coverage.end(), [managed_only](const Json& entry) {
            return fields::is_true(entry, "covered") && (!managed_only || entry["kind"] == "managed");
        });
    };
    Json out = Json::object();
    out["node"] = deps.self.node;
    out["excubitor"] = Json{{"version", deps.version()},
                            {"git_branch", fields::or_null(deps.self.git_branch)},
                            {"git_hash", fields::or_null(deps.self.git_hash)},
                            {"started_at", deps.self.started_at}};
    out["platform"] = deps.self.platform;
    out["listener"] = deps.listener().json();
    out["peers"] = Json{{"registered", db::to_json(counts[0][0])}, {"enabled", db::to_json(counts[0][1])}};
    out["services"] = Json{{"catalog_total", catalog_total}, {"covered", covered(false)}, {"managed", covered(true)}};
    out["update_source"] = update_source(*deps.env);
    return out;
}

} // namespace

MeshSettings mesh_settings(const Json& catalog, const env::Reader& env) {
    const Json* given = fields::member(catalog, "federation");
    const Json federation = given == nullptr ? Json::object() : *given;
    MeshSettings out;
    out.peer_poll_ms = positive(federation, "peer_poll_sec", 60) * 1000;
    out.peer_timeout_ms = positive(federation, "peer_timeout_ms", 5'000);
    out.stale_after_ms = positive(federation, "stale_after_sec", 180) * 1000;
    out.peer_down_after_ms = positive(federation, "peer_down_after_sec", 300) * 1000;
    const std::string notify = lapilli::text::ascii_lower(lapilli::text::js_trim(env.get("EXCUBITOR_FEDERATION_ALERT_NOTIFY").value_or("")));
    out.alert_notify = notify == "1" || notify == "true" || notify == "yes" || notify == "on";
    return out;
}

Json ListenerStatus::json() const { return Json{{"enabled", enabled}, {"listening", listening}, {"error", fields::or_null(error)}}; }

Json resolve_coverage(const Json& services, const std::map<std::string, bool>& prefs) {
    std::vector<Json> out;
    for (const Json& service : services) {
        if (fields::is_true(service, "disabled")) continue;
        const std::string code = fields::text_or_empty(service, "code");
        const auto pref = prefs.find(code);
        const bool managed = has_text(service, "command") || has_text(service, "start_script") || has_text(service, "compose_file") || has_text(service, "exec");
        Json entry = Json::object();
        entry["code"] = code;
        entry["name"] = fields::text_or_empty(service, "name");
        entry["project_code"] = fields::or_null(fields::text(service, "project_code"));
        entry["kind"] = managed ? "managed" : "observed";
        entry["covered"] = pref == prefs.end() || pref->second;
        entry["source"] = pref == prefs.end() ? "catalog" : "override";
        out.push_back(std::move(entry));
    }
    std::stable_sort(out.begin(), out.end(), [](const Json& a, const Json& b) {
        return js::locale_compare(a["code"].get<std::string>(), b["code"].get<std::string>()) < 0;
    });
    return Json(std::move(out));
}

std::map<std::string, bool> read_coverage_prefs(db::Database& database) {
    std::map<std::string, bool> out;
    for (const auto& row : database.all("SELECT code, covered FROM federation_coverage_prefs")) {
        out[db::as_text(row[0]).value_or("")] = db::as_integer(row[1]) == 1;
    }
    return out;
}

void set_coverage_pref(db::Database& database, const std::string& code, std::optional<bool> covered) {
    if (!covered) {
        database.run("DELETE FROM federation_coverage_prefs WHERE code = ?1", {code});
        return;
    }
    database.run("INSERT INTO federation_coverage_prefs (code, covered, updated_at) VALUES (?1, ?2, unixepoch() * 1000)"
                 " ON CONFLICT(code) DO UPDATE SET covered = excluded.covered, updated_at = excluded.updated_at",
                 {code, std::int64_t{*covered ? 1 : 0}});
}

bool is_server_install_candidate(const Json& service) {
    // A web server although it is a game; and personal services that are placed on sites all the same.
    static const std::set<std::string> kGames{"pagus", "ludellus-server", "ludellus-realtime"};
    static const std::set<std::string> kSitePersonal{"actio", "actio-web", "tabula"};
    const std::string code = fields::text_or_empty(service, "code");
    const std::string runtime = fields::text_or_empty(service, "runtime");
    const std::string tier = backend::service_tier(service);
    if (tier == "local-app" || runtime == "app" || runtime == "android") return false;
    const bool site_personal = kSitePersonal.contains(code);
    if (!site_personal && (tier == "personal" || code.ends_with("-web") || code.ends_with("-client"))) return false;
    if (kGames.contains(code) || code == "excubitor" || code == "excubitor-viewer-dmz") return false;
    return !fields::is_true(service, "disabled");
}

Json services_summary(db::Database& database) {
    long long up = 0;
    long long unknown = 0;
    const auto rows = database.all("SELECT si.state FROM services s LEFT JOIN service_instances si ON si.service_id = s.id WHERE s.is_active = 1");
    for (const auto& row : rows) {
        const std::string state = db::as_text(row[0]).value_or("unknown");
        if (state == "running") ++up;
        else if (state == "unknown") ++unknown;
    }
    const auto errors = database.all("SELECT COUNT(*) FROM error_tasks WHERE state = 'open'");
    Json out = Json::object();
    out["service"] = "excubitor";
    out["services_total"] = rows.size();
    out["up"] = up;
    out["down"] = static_cast<long long>(rows.size()) - up - unknown;
    out["unknown"] = unknown;
    out["open_errors"] = db::to_json(errors[0][0]);
    return out;
}

Json node_snapshot(db::Database& database, const std::string& node) {
    Json services = database.objects(
        "SELECT s.code, s.name, COALESCE(si.state, 'unknown') AS state, si.port, si.git_branch FROM services s"
        " LEFT JOIN service_instances si ON si.service_id = s.id WHERE s.is_active = 1 ORDER BY s.code ASC");
    Json out = Json::object();
    out["node"] = node;
    out["summary"] = services_summary(database);
    out["services"] = std::move(services);
    out["host"] = host_sample(database);
    return out;
}

Json recent_operations(db::Database& database, int limit) {
    static const std::set<std::string> kActions{"update", "restart", "deploy", "reflect", "start", "stop", "stash", "bootstrap", "data-export",
                                                "data-import", "concordia-federation-site", "revisor-build"};
    static const std::set<std::string> kStatuses{"queued", "running", "restarting", "succeeded", "failed"};
    static const std::set<std::string> kSources{"origin", "mesh"};
    const Json rows = database.objects("SELECT * FROM federation_operations ORDER BY created_at DESC, rowid DESC LIMIT ?1", {std::int64_t{limit}});
    Json out = Json::array();
    for (const Json& row : rows) {
        const auto steps = lapilli::json::try_parse(fields::text_or_empty(row, "steps"));
        const bool any = steps && steps->is_array() && !steps->empty();
        Json entry = Json::object();
        entry["id"] = row["id"];
        entry["requested_by"] = row["requested_by"];
        entry["target"] = row["target_kind"] == "excubitor" ? Json{{"kind", "excubitor"}}
                                                            : Json{{"kind", "service"}, {"code", fields::text_or_empty(row, "target_code")}};
        entry["action"] = one_of(row, "action", kActions);
        entry["status"] = one_of(row, "status", kStatuses);
        entry["source"] = one_of(row, "source", kSources);
        entry["error"] = column(row, "error");
        entry["last_step"] = any ? fields::or_null(fields::text(steps->back(), "step")) : Json(nullptr);
        entry["created_at"] = column(row, "created_at");
        entry["started_at"] = column(row, "started_at");
        entry["finished_at"] = column(row, "finished_at");
        out.push_back(std::move(entry));
    }
    return out;
}

Json update_source(const env::Reader& env) {
    const std::string given = lapilli::text::js_trim(env.get("EXCUBITOR_UPDATE_SOURCE").value_or(""));
    if (given.empty()) return "origin";
    return given == "origin" || given == "mesh" ? Json(given) : Json(nullptr);
}

Json platform_info(const std::string& hostname, const std::string& node_version) {
    std::string release;
#ifdef _WIN32
    constexpr const char* kOs = "win32";
    // GetVersionEx names Windows 8 to a program without a manifest; RtlGetVersion does not.
    using GetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof version;
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
        const auto get_version = reinterpret_cast<GetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (get_version != nullptr && get_version(&version) == 0) {
            release = std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + "." + std::to_string(version.dwBuildNumber);
        }
    }
#else
#ifdef __APPLE__
    constexpr const char* kOs = "darwin";
#else
    constexpr const char* kOs = "linux";
#endif
    utsname name{};
    if (uname(&name) == 0) release = name.release;
#endif
#if defined(_M_ARM64) || defined(__aarch64__)
    constexpr const char* kArch = "arm64";
#else
    constexpr const char* kArch = "x64";
#endif
    return Json{{"os", kOs}, {"release", release}, {"arch", kArch}, {"hostname", hostname}, {"node_version", node_version}};
}

Json health_payload(const HealthPayloadDeps& deps, const Json& catalog, long long now_ms) {
    constexpr int kRecentOperations = 20;
    const Json& services = fields::list(catalog, "services");
    const auto round = deps.health();
    // The peers' names come through the store's own use of the database: before taking it here.
    Json links = Json::array();
    for (const auto& state : deps.states->of(deps.peers->enabled())) links.push_back(state.link());

    return deps.database->with([&](db::Database& database) {
        const Json snapshot = node_snapshot(database, deps.self.node);
        const Json coverage = resolve_coverage(services, read_coverage_prefs(database));
        const auto startup = startup_codes(database, services);
        std::map<std::string, const Json*> rows;
        for (const Json& row : snapshot["services"]) rows[row["code"].get<std::string>()] = &row;
        std::map<std::string, const Json*> own;
        for (const Json& service : services) own[fields::text_or_empty(service, "code")] = &service;

        static const std::regex kRepository(kRepositoryPattern);
        Json entries = Json::array();
        for (const Json& covered : coverage) {
            const std::string code = covered["code"].get<std::string>();
            const Json& service = *own.at(code);
            const std::string repository = fields::text_or_empty(service, "repo");
            const auto row = rows.find(code);
            Json entry = covered;
            entry["repository"] = std::regex_match(repository, kRepository) ? Json(repository) : Json(nullptr);
            entry["server_install_candidate"] = is_server_install_candidate(service);
            entry["startup"] = startup.contains(code);
            entry["state"] = row == rows.end() ? Json("unknown") : (*row->second)["state"];
            entry["port"] = row == rows.end() ? Json(nullptr) : (*row->second)["port"];
            entry["git_branch"] = row == rows.end() ? Json(nullptr) : (*row->second)["git_branch"];
            entry["health"] = service_health(round.get(), code);
            entries.push_back(std::move(entry));
        }

        Json out = Json::object();
        out["schema"] = kHealthSchema;
        out["node"] = deps.self.node;
        out["generated_at"] = now_ms;
        out["scan"] = Json{{"started_at", round ? Json(round->started_at) : Json(nullptr)},
                           {"completed_at", round ? Json(round->completed_at) : Json(nullptr)},
                           {"duration_ms", round ? Json(std::max(0LL, round->completed_at - round->started_at)) : Json(nullptr)},
                           {"interval_ms", round ? Json(round->interval_ms) : Json(nullptr)}};
        out["summary"] = snapshot["summary"];
        out["host"] = snapshot["host"];
        out["services"] = std::move(entries);
        out["links"] = std::move(links);
        out["node_info"] = node_info(deps, database, coverage, services.size());
        out["operations"] = recent_operations(database, kRecentOperations);
        out["alerts"] = deps.alerts();
        return out;
    });
}

} // namespace excubitor::federation
