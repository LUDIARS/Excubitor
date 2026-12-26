// Domain: http-api
#include "backend/update_routes.hpp"

#include "backend/chain_routes.hpp"
#include "backend/operation_routes.hpp"
#include "backend/service_routes.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"

#include <lapilli/js_math.hpp>

#include <chrono>
#include <cmath>
#include <map>

namespace excubitor::backend {
namespace {

using lapilli::Json;

LocalResponse not_found() { return json_response(Json{{"error", "not_found"}}, 404); }

/** Math.max(1, Math.min(50, Number(limit ?? 5))), 5 when it is no number. */
long long commit_limit(const ApiRequest& request) {
    const auto raw = request.query_value("limit");
    const double value = raw ? lapilli::js_math::js_to_number(*raw) : 5;
    return std::isfinite(value) ? static_cast<long long>(std::max(1.0, std::min(50.0, value))) : 5;
}

constexpr const char* kUseOwnTarget = "Federation の Excubitor サービス本体からデプロイしてください";
bool is_own(const std::string& code) { return code == "excubitor" || code == "excubitor-viewer-dmz"; }

/** service.update as a chain, through the queue of the other operations. */
LocalResponse update_chain(const ApiRequest& request, const UpdateRoutesDeps& deps) {
    const auto start = portus::parse_chain_start(request.http.body);
    if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
    const std::string code = request.param("code");
    update::ApplyOptions options;
    for (const auto& [key, value] : start.value->params.members()) {
        if (key == "ctx") continue;
        bool* wanted = key == "install" ? &options.install : key == "restart" ? &options.restart : nullptr;
        if (wanted == nullptr || !value.is_bool()) return chain_refusal(400, "invalid_body", key + " is not a value this operation takes");
        *wanted = value.as_bool();
    }
    auto params = start.value->params;
    params.set("code", code);
    const OperationChainStart wanted{deps.chains, deps.operation_chains, start.value->context, std::move(params), operations::kServiceUpdateAction};
    return start_operation_chain(wanted, [&]() -> std::variant<operations::Prepared, operations::Rejection> {
        if (is_own(code)) return operations::Rejection{409, "use_excubitor_service_target", kUseOwnTarget};
        if (find_service(*deps.catalog->get(), code) == nullptr) return operations::Rejection{404, "not_found", "service " + code + " is not in the catalog"};
        return operations::prepare_service_update(code, request.actor("launcher"), options, deps.accept);
    });
}

LocalResponse apply(const ApiRequest& request, const UpdateRoutesDeps& deps) {
    if (const Json asked = request.json_or_empty(); deps.chains != nullptr && asked.is_object() && asked.contains("ctx")) return update_chain(request, deps);
    const std::string code = request.param("code");
    if (is_own(code)) {
        return json_response(Json{{"error", "use_excubitor_service_target"},
                                  {"detail", kUseOwnTarget},
                                  {"target", Json{{"kind", "excubitor"}}}}, 409);
    }
    const auto catalog = deps.catalog->get();
    const Json* service = find_service(*catalog, code);
    if (service == nullptr) return not_found();
    fields::BodyReader body(request.json_or_empty());
    update::ApplyOptions options;
    options.install = body.optional_boolean("install").value_or(true);
    options.restart = body.optional_boolean("restart").value_or(true);
    if (!body.ok()) return json_response(Json{{"error", "invalid_body"}}, 400);
    const Json result = update::apply_update(*service, request.actor("launcher"), options, deps.apply);
    return json_response(result, fields::is_true(result, "ok") ? 200 : 400);
}

LocalResponse daily_view(db::SharedDatabase& database) {
    return database.with([](db::Database& db) {
        daily::DailyStore store(db);
        Json runs = Json::array();
        for (Json run : store.runs()) {
            const bool pending = run.contains("checkpoint") && !run["checkpoint"].is_null();
            run.erase("checkpoint");
            run["recoveryPending"] = pending;
            runs.push_back(std::move(run));
        }
        return json_response(Json{{"settings", daily::daily_settings_json(store.read_settings())}, {"runs", std::move(runs)}});
    });
}

LocalResponse save_daily(const ApiRequest& request, db::SharedDatabase& database) {
    const auto given = lapilli::json::try_parse(request.http.body);
    fields::BodyReader body(given ? *given : Json(nullptr));
    (void)body.boolean("enabled");
    const auto time = body.text("time");
    if (time && !daily::valid_daily_time(*time)) body.field_error("time", "Invalid");
    const auto timezone = body.text("timezone", {false, 1, 100});
    if (timezone && !daily::valid_timezone(*timezone)) body.field_error("timezone", "Invalid IANA timezone");
    body.strict({"enabled", "time", "timezone"});
    if (!body.ok()) return json_response(Json{{"error", "invalid_settings"}, {"detail", body.flatten()}}, 400);
    const auto settings = daily::parse_daily_settings(*given);
    return database.with([&](db::Database& db) {
        daily::DailyStore store(db);
        if (settings.enabled) {
            for (const Json& run : store.runs()) {
                if (fields::text(run, "status") != "failed" || fields::member(run, "checkpoint") == nullptr) continue;
                return json_response(Json{{"error", "recovery_requires_attention"},
                                          {"detail", "Restore the affected service before enabling automatic updates"}}, 409);
            }
        }
        store.save_settings(settings);
        return json_response(Json{{"settings", daily::daily_settings_json(settings)}});
    });
}

/** The first step that failed. */
Json failed_step(const Json& payload) {
    for (const Json& step : fields::list(payload, "steps")) {
        if (!fields::is_true(step, "ok")) return fields::or_null(fields::text(step, "step"));
    }
    return nullptr;
}

LocalResponse deploy_status(const CatalogState& catalog_state, const Updates& updates, db::SharedDatabase& database) {
    const auto catalog = catalog_state.get();
    const auto last = updates.last();
    std::map<std::string, const update::UpdateStatus*> by_code;
    if (last.captured_at != 0) {
        for (const auto& status : last.updates) by_code[status.code] = &status;
    }
    std::map<std::string, db::Row> rows;
    std::map<std::string, db::Row> last_updates;
    std::map<std::string, db::Value> last_starts;
    database.with([&](db::Database& db) {
        for (auto& row : db.all(R"SQL(
            SELECT s.code, si.state, si.git_hash, si.disk_version, si.reported_version, lh.ok, lh.probed_at
            FROM services s
            LEFT JOIN service_instances si ON si.service_id = s.id
            LEFT JOIN liveness_history lh ON lh.id = (
                SELECT lh2.id FROM liveness_history lh2 WHERE lh2.service_instance_id = si.id ORDER BY lh2.probed_at DESC, lh2.id DESC LIMIT 1
            )
            WHERE s.is_active = 1
        )SQL")) rows[db::as_text(row[0]).value_or("")] = row;
        // The newest row of each service (SQLite takes the other columns from the MAX(id) row).
        for (auto& row : db.all("SELECT target_id, MAX(id), ts, payload FROM audit_log WHERE action = 'service.update' GROUP BY target_id")) {
            last_updates[db::as_text(row[0]).value_or("")] = row;
        }
        for (auto& row : db.all("SELECT target_id, MAX(ts) FROM audit_log WHERE action IN ('service.start', 'service.restart') GROUP BY target_id")) {
            last_starts[db::as_text(row[0]).value_or("")] = row[1];
        }
        return true;
    });
    Json services = Json::array();
    for (const Json& service : fields::list(*catalog, "services")) {
        const std::string code = fields::text_or_empty(service, "code");
        const auto found = rows.find(code);
        const db::Row row = found == rows.end() ? db::Row(7) : found->second;
        const auto status = by_code.find(code);
        const bool known = status != by_code.end() && !status->second->note;
        const auto updated = last_updates.find(code);
        DeployFacts facts;
        if (known) facts.behind = status->second->behind;
        facts.state = db::as_text(row[1]).value_or("unknown");
        facts.versions = reconcile_status(db::as_text(row[3]), db::as_text(row[4]));
        if (const auto ok = db::as_integer(row[5])) facts.health_ok = *ok != 0;
        Json last_update = nullptr;
        if (updated != last_updates.end()) {
            const Json payload = lapilli::json::try_parse(db::as_text(updated->second[3]).value_or("")).value_or(Json::object());
            facts.last_update_ok = fields::boolean(payload, "ok");
            last_update = Json{{"at", fields::or_null(db::as_integer(updated->second[2]))}, {"ok", fields::or_null(facts.last_update_ok)},
                               {"failed_step", failed_step(payload)}};
        }
        const auto stage = deploy_stage(facts);
        Json item = Json::object();
        item["code"] = code;
        item["stage"] = stage.stage;
        item["reason"] = stage.reason;
        item["branch"] = known ? fields::or_null(status->second->branch) : Json(nullptr);
        item["behind"] = fields::or_null(facts.behind);
        item["git_hash"] = fields::or_null(db::as_text(row[2]));
        item["disk_version"] = fields::or_null(db::as_text(row[3]));
        item["reported_version"] = fields::or_null(db::as_text(row[4]));
        item["last_update"] = std::move(last_update);
        const auto started = last_starts.find(code);
        item["last_start_at"] = started == last_starts.end() ? Json(nullptr) : fields::or_null(db::as_integer(started->second));
        item["state"] = facts.state;
        item["health_ok"] = fields::or_null(facts.health_ok);
        item["health_checked_at"] = fields::or_null(db::as_integer(row[6]));
        services.push_back(std::move(item));
    }
    return json_response(Json{{"updates_checked_at", last.captured_at == 0 ? Json(nullptr) : Json(last.captured_at)},
                              {"updates_fetched", last.fetched}, {"services", std::move(services)}});
}

} // namespace

DeployStage deploy_stage(const DeployFacts& facts) {
    if (facts.behind && *facts.behind > 0) {
        if (facts.last_update_ok == false) return {"update_failed", "前回の更新が途中で止まり、origin より " + std::to_string(*facts.behind) + " コミット遅れている"};
        return {"behind", "origin より " + std::to_string(*facts.behind) + " コミット遅れている"};
    }
    if (facts.last_update_ok == false) return {"update_failed", "前回の更新が途中で止まった"};
    if (facts.state == "stopped" || facts.state == "crashed") return {"stopped", "サービスが動いていない"};
    if (facts.versions == "mismatch") return {"restart_pending", "手元のコードは新しいが、動いているのは前の版 (再起動が要る)"};
    if (facts.health_ok == false) return {"unhealthy", "起動しているが、確認に答えない"};
    if (!facts.behind) return {"unknown", "origin との差をまだ確かめられない"};
    if (facts.health_ok == true) return {"done", "最新のコードで動き、確認にも答えている"};
    return {"unknown", "動いているかを確かめられない"};
}

Updates::Snapshot Updates::last() const {
    std::lock_guard lock(mutex_);
    Snapshot copy = copy_;
    copy.refreshing = job_.running();
    return copy;
}

Updates::Snapshot Updates::snapshot(bool fetch) {
    Snapshot copy = last();
    const bool stale = copy.captured_at == 0 || deps_.now_ms() - copy.captured_at >= deps_.cache_ms;
    if (stale || (fetch && !copy.fetched)) refresh(fetch);
    if (copy.captured_at == 0) {
        copy.updates.clear();
        for (const Json& service : fields::list(*deps_.catalog->get(), "services")) {
            update::UpdateStatus status;
            status.code = fields::text_or_empty(service, "code");
            status.repo_dir = update::repo_dir_of(service);
            status.note = "refreshing";
            copy.updates.push_back(std::move(status));
        }
    }
    copy.refreshing = job_.running();
    return copy;
}

void Updates::refresh(bool fetch) {
    if (fetch && !fetching_) fetch_wanted_ = true;
    job_.start([this](const std::atomic<bool>& cancel) {
        do {
            fetching_ = fetch_wanted_.exchange(false);
            check(fetching_, cancel);
            fetching_ = false;
        } while (fetch_wanted_ && !cancel);
    });
}

void Updates::check(bool fetch, const std::atomic<bool>& cancel) {
    try {
        auto updates = deps_.checkouts->check_all(*deps_.catalog->get(), fetch, &cancel);
        if (cancel) return;
        long long available = 0;
        for (const auto& status : updates) available += status.behind > 0 ? 1 : 0;
        deps_.log(30, "checked updates", Json{{"count", updates.size()}, {"available", available}, {"fetch", fetch}});
        std::lock_guard lock(mutex_);
        copy_ = {std::move(updates), fetch, deps_.now_ms(), false};
    } catch (const std::exception& error) {
        deps_.log(40, "update status refresh failed", Json{{"err", error.what()}, {"fetch", fetch}});
    }
}

void add_update_routes(ApiRouter& router, Updates& updates, UpdateRoutesDeps deps) {
    /** `answer(service)` for a service of the catalog, else 404. */
    const auto for_service = [deps](const auto& answer) {
        return [deps, answer](const ApiRequest& request) {
            const auto catalog = deps.catalog->get();
            const Json* service = find_service(*catalog, request.param("code"));
            return service == nullptr ? not_found() : json_response(answer(request, *service));
        };
    };
    router.add("GET", "/api/v1/updates", [&updates](const ApiRequest& request) {
        const auto snapshot = updates.snapshot(request.query_value("fetch") == "1");
        Json list = Json::array();
        for (const auto& status : snapshot.updates) list.push_back(status.to_json());
        return json_response(Json{{"updates", std::move(list)}, {"fetched", snapshot.fetched}, {"refreshing", snapshot.refreshing}});
    });
    router.add("GET", "/api/v1/services/:code/commits", for_service([deps](const ApiRequest& request, const Json& service) {
        Json answer{{"code", request.param("code")}};
        answer.update(deps.checkouts->recent_commits(service, commit_limit(request)));
        return answer;
    }));
    router.add("GET", "/api/v1/services/:code/branches", for_service([deps](const ApiRequest&, const Json& service) {
        return deps.checkouts->branch_status(service);
    }));
    router.add("GET", "/api/v1/services/:code/update", for_service([deps](const ApiRequest&, const Json& service) {
        return deps.checkouts->check(service, true).to_json();
    }));
    router.add("POST", "/api/v1/services/:code/update", [deps](const ApiRequest& request) { return apply(request, deps); });
    router.add("GET", "/api/v1/daily-update", [deps](const ApiRequest&) { return daily_view(*deps.database); });
    router.add("PUT", "/api/v1/daily-update", [deps](const ApiRequest& request) { return save_daily(request, *deps.database); });
    router.add("POST", "/api/v1/daily-update/runs/:id/recover", [deps](const ApiRequest& request) {
        const bool accepted = deps.database->with([&](db::Database& db) { return daily::DailyStore(db).retry_recovery(request.param("id")); });
        return accepted ? json_response(Json{{"accepted", true}}, 202) : json_response(Json{{"error", "recovery_unavailable_or_busy"}}, 409);
    });
    router.add("GET", "/api/v1/deploy-status", [deps, &updates](const ApiRequest&) { return deploy_status(*deps.catalog, updates, *deps.database); });
}

} // namespace excubitor::backend
