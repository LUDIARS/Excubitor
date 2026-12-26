// Domain: launch
#include "backend/launch_routes.hpp"

#include "backend/chain_routes.hpp"
#include "backend/project_view.hpp"
#include "catalog/editor.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "supervisor/launch.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <filesystem>

namespace excubitor::backend {
namespace {

using lapilli::Json;
namespace sv = supervisor;

LocalResponse invalid_body() { return json_response(Json{{"error", "invalid_body"}}, 400); }
LocalResponse not_found() { return json_response(Json{{"error", "not_found"}}, 404); }

Json profile_json(const sv::LaunchProfile& profile) {
    return Json{{"configured", profile.configured}, {"auto_launch", profile.auto_launch}, {"selection", profile.selection},
                {"updated_at", fields::or_null(profile.updated_at)}};
}

Json results_json(const std::vector<sv::LaunchItemResult>& results) {
    Json out = Json::array();
    for (const auto& item : results) out.push_back(Json{{"code", item.code}, {"ok", item.ok}, {"skipped", item.skipped}, {"message", item.message}});
    return out;
}

/** What the plan is made of, read now. */
Json plan_of(const CatalogState& catalog, db::SharedDatabase& database, const sv::LaunchProfile& profile, std::optional<std::set<std::string>> tiers) {
    PlanInput input;
    input.selection.insert(profile.selection.begin(), profile.selection.end());
    input.tiers = std::move(tiers);
    database.with([&input](db::Database& db) {
        input.states = read_states(db);
        input.corpus_prefs = sv::read_corpus_prefs(db);
        input.autostart_prefs = sv::read_autostart_prefs(db);
        return true;
    });
    return plan_projects(fields::list(*catalog.get(), "services"), input);
}

class Launcher {
public:
    explicit Launcher(LaunchRoutesDeps deps) : deps_(std::move(deps)) {}

    LocalResponse plan(const ApiRequest& request) const {
        const auto profile = read_profile();
        const Json projects = plan_json(profile, parse_tier_filter(request.query_value("tier").value_or("")));
        Json body = Json::object();
        body["profile"] = profile_json(profile);
        body["tiers"] = tier_order();
        body["projects"] = projects;
        return json_response(body);
    }

    LocalResponse save_profile(const ApiRequest& request) const {
        fields::BodyReader body(request.json_or_empty());
        const auto selection = body.texts("selection");
        const auto auto_launch = body.optional_boolean("auto_launch");
        if (!body.ok()) return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
        deps_.database->with([&](db::Database& db) {
            sv::save_launch_profile(db, *selection, auto_launch.value_or(true), deps_.now_ms());
            return true;
        });
        return json_response(Json{{"ok", true}, {"profile", profile_json(read_profile())}});
    }

    LocalResponse preflight(const ApiRequest& request) const {
        const auto codes = codes_of(request);
        if (!codes) return invalid_body();
        const auto catalog = deps_.catalog->get();
        const Json& services = fields::list(*catalog, "services");
        return json_response(sv::preflight_report_json(sv::run_preflight(services, sv::expand_with_dependencies(services, *codes),
                                                                         preflight_deps(), process::list_listeners())));
    }

    LocalResponse start(const ApiRequest& request) const {
        if (is_chain(request)) return chain(request, chain::kLaunchStart);
        const auto codes = codes_of(request);
        if (!codes) return invalid_body();
        sv::StartSelectionOptions options;
        options.actor = request.actor("launcher");
        options.control = control();
        options.preflight = preflight_deps();
        options.corpus_prefs = deps_.database->with([](db::Database& db) { return sv::read_corpus_prefs(db); });
        options.tier_gap = deps_.tier_gap;
        std::vector<sv::ServicePreflight> report;
        const auto results = sv::start_selection(*deps_.catalog->get(), *codes, options, &report);
        deps_.log(30, "startSelection complete",
                  Json{{"started", std::count_if(results.begin(), results.end(), [](const auto& item) { return item.ok; })},
                       {"skipped", std::count_if(results.begin(), results.end(), [](const auto& item) { return item.skipped; })}});
        return json_response(Json{{"preflight", sv::preflight_report_json(report)}, {"results", results_json(results)}});
    }

    LocalResponse stop(const ApiRequest& request) const {
        if (is_chain(request)) return chain(request, chain::kLaunchStop);
        const auto codes = codes_of(request);
        if (!codes) return invalid_body();
        return json_response(Json{{"results", results_json(sv::stop_selection(*deps_.catalog->get(), *codes, request.actor("launcher"), control()))}});
    }

    /** corpus-pref and autostart-pref: true, false, or null for the catalog's value. */
    LocalResponse save_pref(const ApiRequest& request, const char* key, void (*save)(db::Database&, const std::string&, std::optional<bool>)) const {
        const std::string code = request.param("code");
        if (find_service(*deps_.catalog->get(), code) == nullptr) return not_found();
        const Json body = request.json_or_empty();
        if (!body.is_object() || !body.contains(key) || !(body[key].is_boolean() || body[key].is_null())) return invalid_body();
        deps_.database->with([&](db::Database& db) {
            save(db, code, body[key].is_null() ? std::nullopt : std::optional<bool>(body[key].get<bool>()));
            return true;
        });
        return json_response(Json{{"ok", true}, {"code", code}, {key, body[key]}});
    }

    LocalResponse projects() const {
        const Json plan = plan_json(read_profile(), std::nullopt);
        std::vector<std::string> codes;
        for (const Json& project : plan) {
            for (const Json& service : project["services"]) codes.push_back(fields::text_or_empty(service, "code"));
        }
        const auto downtime = deps_.downtime->read(codes);
        return json_response(Json{{"projects", deps_.database->with([&](db::Database& db) { return project_view(plan, db, downtime); })}});
    }

    LocalResponse save_catalog_info(const ApiRequest& request) const {
        const std::string code = request.param("code");
        if (find_service(*deps_.catalog->get(), code) == nullptr) return not_found();
        fields::BodyReader body(request.json_or_empty());
        const auto project_code = body.nullable_text("project_code", {true, 1, 80});
        const auto subdomain = body.nullable_text("subdomain", {true, std::nullopt, 120});
        const auto frontend_url = body.nullable_text("frontend_url", {true, std::nullopt, 300});
        if (!body.ok()) {
            deps_.log(40, "catalog info update invalid body", Json{{"code", code}, {"detail", body.flatten()}});
            return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
        }
        try {
            catalog::CatalogPatch patch;
            if (project_code.present) patch.emplace_back("project_code", project_code.value);
            const auto label = subdomain.present ? clean_subdomain(subdomain.value) : std::nullopt;
            if (subdomain.present) patch.emplace_back("subdomain", label);
            if (frontend_url.present) patch.emplace_back("frontend_url", clean_frontend_url(frontend_url.value));
            if (subdomain.present) patch.emplace_back("domain", label ? std::optional(*label + "${DOMAIN_ROOT}") : std::nullopt);
            const Json updated = catalog::update_service_catalog_info(code, patch, deps_.fragments());
            deps_.log(30, "catalog info update complete", Json{{"code", code}, {"updated", updated}});
            Json answer{{"ok", true}, {"code", code}, {"updated", updated}};
            try {
                deps_.reload_catalog("catalog info edit");
            } catch (const std::exception& error) {
                // The file is written; that it could not be read again is told beside it.
                deps_.log(40, "catalog reload after an info update failed", Json{{"code", code}, {"err", error.what()}});
                answer["warning"] = "catalog_reload_failed";
                answer["message"] = error.what();
            }
            return json_response(answer);
        } catch (const std::exception& error) {
            deps_.log(50, "catalog info update failed", Json{{"code", code}, {"err", error.what()}});
            return json_response(Json{{"error", "catalog_info_update_failed"}, {"message", error.what()}}, 400);
        }
    }

private:
    [[nodiscard]] bool is_chain(const ApiRequest& request) const {
        const Json body = request.json_or_empty();
        return deps_.chains != nullptr && body.is_object() && body.contains("ctx");
    }

    /** launch.start and launch.stop as a chain: one unit a tier, a service and a step (spec/interface/service-control.md). */
    [[nodiscard]] LocalResponse chain(const ApiRequest& request, std::uint16_t operation) const {
        const auto start = portus::parse_chain_start(request.http.body);
        if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
        const Json body = request.json_or_empty();
        for (const auto& item : body.items()) {
            if (item.key() != "ctx" && item.key() != "codes") return chain_refusal(400, "invalid_body", item.key() + " is not a value this operation takes");
        }
        const auto codes = codes_of(request);
        if (!codes) return chain_refusal(400, "invalid_body", "codes must be a list of service codes");
        chain::LaunchPlan plan;
        plan.catalog = *deps_.catalog->get();
        plan.codes = *codes;
        plan.actor = request.actor("launcher");
        plan.unit_limit = start.value->context.unit_limit;
        if (operation == chain::kLaunchStart) {
            const auto prefs = deps_.database->with([](db::Database& db) { return sv::read_corpus_prefs(db); });
            plan.codes = sv::with_corpus_if_needed(plan.catalog, sv::expand_with_dependencies(fields::list(plan.catalog, "services"), *codes), prefs);
            plan.preflight = preflight_deps();
        }
        // A chain that is there already answers whatever became of the catalog and of the others.
        if (!deps_.chains->known(start.value->context)) {
            if (chain::too_many_services(plan, operation)) return chain_refusal(400, "too_many_services", "the services do not fit into unitLimit");
            if (deps_.launch->busy()) return chain_refusal(409, "launch_busy", "another launch is under way");
        }
        return chain_response(deps_.chains->start({operation, 1, start.value->context, portus::chain_request_digest(operation, 1, start.value->params), deps_.launch->run(operation, std::move(plan))}));
    }

    [[nodiscard]] sv::LaunchProfile read_profile() const {
        return deps_.database->with([](db::Database& db) { return sv::read_launch_profile(db); });
    }

    [[nodiscard]] Json plan_json(const sv::LaunchProfile& profile, std::optional<std::set<std::string>> tiers) const {
        return plan_of(*deps_.catalog, *deps_.database, profile, std::move(tiers));
    }

    /** The body's codes, else the saved selection; nullopt for a wrong body. */
    [[nodiscard]] std::optional<std::vector<std::string>> codes_of(const ApiRequest& request) const {
        fields::BodyReader body(request.json_or_empty());
        auto codes = body.optional_texts("codes");
        if (!body.ok()) return std::nullopt;
        return codes ? std::move(*codes) : read_profile().selection;
    }

    [[nodiscard]] sv::PreflightDeps preflight_deps() const {
        sv::PreflightDeps out;
        out.exists = [](const std::string& path) {
            std::error_code ec;
            return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
        };
        out.inject_env = [env = deps_.service_env](const Json& service) {
            process::EnvList list;
            const Json resolved = env->resolve(service);
            for (const auto& item : resolved.items()) {
                if (item.value().is_string()) list.emplace_back(item.key(), item.value().get<std::string>());
            }
            return list;
        };
        out.infisical = [env = deps_.service_env](const Json& service) { return env->infisical(service); };
        return out;
    }

    [[nodiscard]] std::function<sv::ControlResult(const Json&, const std::string&, const std::string&)> control() const {
        return [adapter = deps_.control](const Json& service, const std::string& action, const std::string& actor) {
            const Json result = adapter->control(fields::text_or_empty(service, "code"), action, actor);
            sv::ControlResult out;
            out.ok = fields::is_true(result, "ok");
            out.stdout_text = fields::text_or_empty(result, "stdout");
            out.stderr_text = fields::text_or_empty(result, "stderr");
            return out;
        };
    }

    LaunchRoutesDeps deps_;
};

} // namespace

std::optional<std::string> clean_subdomain(const std::optional<std::string>& input) {
    std::string label = lapilli::text::ascii_lower(lapilli::text::js_trim(input.value_or("")));
    if (label.empty()) return std::nullopt;
    while (!label.empty() && label.back() == '.') label.pop_back();
    const auto alphanumeric = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    const bool valid = !label.empty() && label.size() <= 63 && alphanumeric(label.front()) && alphanumeric(label.back()) &&
                       std::all_of(label.begin(), label.end(), [&](char c) { return alphanumeric(c) || c == '-'; });
    if (!valid) throw std::runtime_error("subdomain must be a hostname label");
    return label;
}

std::optional<std::string> clean_frontend_url(const std::optional<std::string>& input) {
    const std::string raw = lapilli::text::js_trim(input.value_or(""));
    if (raw.empty()) return std::nullopt;
    auto url = lapilli::url::parse(raw.find("://") != std::string::npos ? raw : "https://" + raw);
    if (!url) throw std::runtime_error("Invalid URL");
    if (url->protocol != "http:" && url->protocol != "https:") throw std::runtime_error("frontend_url must be an http or https URL");
    url->hash.clear();
    std::string text = url->href();
    if (text.back() == '/') text.pop_back();
    return text;
}

void add_launch_routes(ApiRouter& router, LaunchRoutesDeps deps) {
    const auto launcher = std::make_shared<const Launcher>(std::move(deps));
    router.add("GET", "/api/v1/launch/plan", [launcher](const ApiRequest& request) { return launcher->plan(request); });
    router.add("PUT", "/api/v1/launch/profile", [launcher](const ApiRequest& request) { return launcher->save_profile(request); });
    router.add("POST", "/api/v1/launch/preflight", [launcher](const ApiRequest& request) { return launcher->preflight(request); });
    router.add("POST", "/api/v1/launch/start", [launcher](const ApiRequest& request) { return launcher->start(request); });
    router.add("POST", "/api/v1/launch/stop", [launcher](const ApiRequest& request) { return launcher->stop(request); });
    router.add("PUT", "/api/v1/services/:code/corpus-pref",
               [launcher](const ApiRequest& request) { return launcher->save_pref(request, "uses_corpus", sv::set_corpus_pref); });
    router.add("PUT", "/api/v1/services/:code/autostart-pref",
               [launcher](const ApiRequest& request) { return launcher->save_pref(request, "autostart", sv::set_autostart_pref); });
    router.add("GET", "/api/v1/projects", [launcher](const ApiRequest&) { return launcher->projects(); });
    router.add("PUT", "/api/v1/services/:code/catalog-info", [launcher](const ApiRequest& request) { return launcher->save_catalog_info(request); });
}

Json project_cards(const CatalogState& catalog, db::SharedDatabase& database) {
    const auto profile = database.with([](db::Database& db) { return sv::read_launch_profile(db); });
    const Json plan = plan_of(catalog, database, profile, std::nullopt);
    return database.with([&plan](db::Database& db) { return project_view(plan, db, {}); });
}

} // namespace excubitor::backend
