// Domain: launch
#include "supervisor/launch.hpp"

#include "process/port_rules.hpp"

#include <algorithm>
#include <exception>
#include <functional>
#include <set>
#include <thread>

namespace excubitor::supervisor {
namespace {

std::optional<std::string> text_field(const Json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

bool truthy_bool(const Json& object, const char* key) {
    if (!object.is_object()) return false;
    const auto found = object.find(key);
    return found != object.end() && found->is_boolean() && found->get<bool>();
}

std::optional<bool> optional_bool(const Json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_boolean()) return std::nullopt;
    return found->get<bool>();
}

std::string code_of(const Json& service) { return text_field(service, "code").value_or(""); }

const Json& services_of(const Json& catalog) {
    static const Json empty = Json::array();
    if (catalog.is_object()) {
        const auto found = catalog.find("services");
        if (found != catalog.end() && found->is_array()) return *found;
    }
    return empty;
}

std::map<std::string, bool> read_pref_column(db::Database& database, const std::string& column) {
    std::map<std::string, bool> prefs;
    for (const auto& row : database.all("SELECT code, " + column + " FROM service_prefs WHERE " + column + " IS NOT NULL")) {
        const auto code = row.size() > 0 ? db::as_text(row[0]) : std::nullopt;
        const auto value = row.size() > 1 ? db::as_integer(row[1]) : std::nullopt;
        if (code && value) prefs[*code] = *value == 1;
    }
    return prefs;
}

/** A row holds both overrides, so going back to the catalog clears the column and keeps the row. */
void write_pref_column(db::Database& database, const std::string& column, const std::string& code, std::optional<bool> value) {
    if (!value) {
        database.run("UPDATE service_prefs SET " + column + " = NULL, updated_at = unixepoch() * 1000 WHERE code = ?1", {code});
        return;
    }
    database.run("INSERT INTO service_prefs (code, " + column + ", updated_at) VALUES (?1, ?2, unixepoch() * 1000) ON CONFLICT(code) DO UPDATE SET " +
                     column + " = excluded." + column + ", updated_at = excluded.updated_at",
                 {code, static_cast<std::int64_t>(*value ? 1 : 0)});
}

std::string error_message(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "unknown error";
    }
}

} // namespace

int start_tier(const Json& service) {
    const auto key = text_field(service, "project_code").value_or(code_of(service));
    if (key == "infra") return 0;
    if (key == "cernere") return 1;
    if (key == "corpus") return 2;
    return truthy_bool(service, "uses_corpus") ? 3 : 5;
}

std::vector<std::string> expand_with_dependencies(const Json& services, const std::vector<std::string>& codes) {
    std::map<std::string, const Json*> by_code;
    for (const auto& service : services) by_code[code_of(service)] = &service;  // later entries win, as a Map
    std::vector<std::string> out;
    std::set<std::string> seen;
    std::set<std::string> visiting;
    std::function<void(const std::string&)> visit = [&](const std::string& code) {
        if (seen.count(code) > 0 || visiting.count(code) > 0) return;
        visiting.insert(code);
        const auto found = by_code.find(code);
        if (found != by_code.end() && found->second->is_object()) {
            const auto deps = found->second->find("depends_on");
            if (deps != found->second->end() && deps->is_array()) {
                for (const auto& dep : *deps) {
                    if (dep.is_string()) visit(dep.get<std::string>());
                }
            }
        }
        visiting.erase(code);
        seen.insert(code);
        out.push_back(code);
    };
    for (const auto& code : codes) visit(code);
    return out;
}

std::vector<OrderedTier> order_for_start(const Json& services, const std::vector<std::string>& codes) {
    const std::set<std::string> want(codes.begin(), codes.end());
    std::map<std::string, std::size_t> code_order;
    for (std::size_t i = 0; i < codes.size(); ++i) code_order[codes[i]] = i;  // the last index, as a Map
    std::map<int, std::vector<Json>> buckets;
    for (const auto& service : services) {
        if (want.count(code_of(service)) == 0) continue;
        buckets[start_tier(service)].push_back(service);
    }
    std::vector<OrderedTier> tiers;
    for (auto& [tier, members] : buckets) {
        std::stable_sort(members.begin(), members.end(), [&](const Json& a, const Json& b) {
            const auto ia = code_order.find(code_of(a));
            const auto ib = code_order.find(code_of(b));
            return (ia == code_order.end() ? 0 : ia->second) < (ib == code_order.end() ? 0 : ib->second);
        });
        tiers.push_back({tier, std::move(members)});
    }
    return tiers;
}

bool effective_autostart(const Json& service, const std::map<std::string, bool>& prefs) {
    const auto found = prefs.find(code_of(service));
    if (found != prefs.end()) return found->second;
    return optional_bool(service, "autostart").value_or(false);
}

std::vector<std::string> with_corpus_if_needed(const Json& catalog, const std::vector<std::string>& selection,
                                               const std::map<std::string, bool>& corpus_prefs) {
    const std::set<std::string> want(selection.begin(), selection.end());
    bool any_uses_corpus = false;
    bool has_corpus = false;
    for (const auto& service : services_of(catalog)) {
        const auto code = code_of(service);
        if (code == "corpus") has_corpus = true;
        if (want.count(code) == 0) continue;
        const auto found = corpus_prefs.find(code);
        const bool uses = found != corpus_prefs.end() ? found->second : optional_bool(service, "uses_corpus").value_or(false);
        if (uses) any_uses_corpus = true;
    }
    if (!any_uses_corpus || !has_corpus || want.count("corpus") > 0) return selection;
    std::vector<std::string> out{"corpus"};
    out.insert(out.end(), selection.begin(), selection.end());
    return out;
}

std::map<std::string, bool> read_autostart_prefs(db::Database& database) {
    return read_pref_column(database, "autostart");
}

std::map<std::string, bool> read_corpus_prefs(db::Database& database) {
    return read_pref_column(database, "uses_corpus");
}

void save_launch_profile(db::Database& database, const std::vector<std::string>& selection, bool auto_launch, long long now_ms) {
    database.run("UPDATE launch_profile SET selection = ?1, auto_launch = ?2, configured = 1, updated_at = ?3 WHERE id = 1",
                 {lapilli::json::stringify(Json(selection)), static_cast<std::int64_t>(auto_launch ? 1 : 0), static_cast<std::int64_t>(now_ms)});
}

void set_autostart_pref(db::Database& database, const std::string& code, std::optional<bool> value) {
    write_pref_column(database, "autostart", code, value);
}

void set_corpus_pref(db::Database& database, const std::string& code, std::optional<bool> value) {
    write_pref_column(database, "uses_corpus", code, value);
}

LaunchProfile read_launch_profile(db::Database& database) {
    LaunchProfile profile;
    const auto rows = database.all("SELECT configured, auto_launch, selection, updated_at FROM launch_profile WHERE id = 1 LIMIT 1");
    if (rows.empty()) return profile;
    const auto& row = rows.front();
    profile.configured = db::as_integer(row[0]).value_or(0) != 0;
    profile.auto_launch = db::as_integer(row[1]).value_or(0) != 0;
    profile.updated_at = db::as_integer(row[3]);
    // parseSelection: a JSON array of strings; anything else is empty.
    if (const auto raw = db::as_text(row[2])) {
        if (const auto parsed = lapilli::json::try_parse(*raw)) {
            if (parsed->is_array()) {
                for (const auto& item : *parsed) {
                    if (item.is_string()) profile.selection.push_back(item.get<std::string>());
                }
            }
        }
    }
    return profile;
}

std::vector<LaunchItemResult> start_selection(const Json& catalog, const std::vector<std::string>& selected,
                                              const StartSelectionOptions& options, std::vector<ServicePreflight>* report) {
    const auto& services = services_of(catalog);
    const auto codes = with_corpus_if_needed(catalog, expand_with_dependencies(services, selected), options.corpus_prefs);
    const auto should_stop = [&] { return options.should_stop && options.should_stop(); };

    std::set<std::string> not_ready;
    if (report != nullptr) {
        *report = run_preflight(services, codes, options.preflight, process::list_listeners());
        for (const auto& item : *report) {
            if (!item.ready) not_ready.insert(item.code);
        }
    } else {
        const std::set<std::string> want(codes.begin(), codes.end());
        for (const auto& service : services) {
            if (want.count(code_of(service)) == 0) continue;
            if (preflight_failure(service, options.preflight)) not_ready.insert(code_of(service));
        }
    }

    const auto tiers = order_for_start(services, codes);
    std::vector<LaunchItemResult> results;
    for (std::size_t i = 0; i < tiers.size(); ++i) {
        if (should_stop()) break;
        bool stop = false;
        for (const auto& service : tiers[i].services) {
            if (should_stop()) {
                stop = true;
                break;
            }
            const auto code = code_of(service);
            if (truthy_bool(service, "disabled")) {
                results.push_back({code, false, true, "disabled in catalog"});
                continue;
            }
            if (not_ready.count(code) > 0) {
                results.push_back({code, false, true, "preflight not ready"});
                continue;
            }
            try {
                const auto result = options.control(service, "start", options.actor);
                results.push_back({code, result.ok, false, result.ok ? result.stdout_text : result.stderr_text});
                if (should_stop()) {
                    stop = true;
                    break;
                }
            } catch (const std::exception& error) {
                results.push_back({code, false, false, error.what()});
            }
        }
        if (stop) break;
        if (i + 1 < tiers.size() && !should_stop()) {
            if (options.sleep) {
                options.sleep(options.tier_gap);
            } else {
                std::this_thread::sleep_for(options.tier_gap);
            }
        }
    }
    return results;
}

std::vector<LaunchItemResult> stop_selection(const Json& catalog, const std::vector<std::string>& codes, const std::string& actor,
                                             const std::function<ControlResult(const Json&, const std::string&, const std::string&)>& control) {
    auto tiers = order_for_start(services_of(catalog), codes);
    std::vector<LaunchItemResult> results;
    for (auto tier = tiers.rbegin(); tier != tiers.rend(); ++tier) {
        for (const auto& service : tier->services) {
            const auto code = code_of(service);
            try {
                const auto result = control(service, "stop", actor);
                results.push_back({code, result.ok, false, result.ok ? result.stdout_text : result.stderr_text});
            } catch (const std::exception& error) {
                results.push_back({code, false, false, error.what()});
            }
        }
    }
    return results;
}

AutostartResult run_autostart(const Json& catalog, const AutostartDeps& deps) {
    AutostartResult result;
    const auto should_stop = [&] { return deps.should_stop && deps.should_stop(); };
    for (const auto& service : services_of(catalog)) {
        if (should_stop()) break;
        if (!effective_autostart(service, deps.prefs)) continue;
        const auto code = code_of(service);
        if (truthy_bool(service, "disabled") || !process::is_local_process_runtime(text_field(service, "runtime").value_or(""))
            || (deps.is_managed && deps.is_managed(code))) {
            result.skipped.push_back(code);
            continue;
        }
        try {
            const auto env = deps.inject_env(service);
            if (should_stop()) break;
            deps.spawn(service, env);
            result.started.push_back(code);
        } catch (...) {
            deps.on_failure(code, error_message(std::current_exception()));
            result.failed.push_back(code);
        }
    }
    return result;
}

} // namespace excubitor::supervisor
