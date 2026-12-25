// Domain: http-api
#include "backend/auto_fix_routes.hpp"

#include "common/json_fields.hpp"

namespace excubitor::backend {
namespace {

using lapilli::Json;

LocalResponse refused(const char* error, int status) { return json_response(Json{{"error", error}}, status); }

using Start = auto_fix::RunEnd (auto_fix::RepairRunner::*)(const auto_fix::Problem&);

LocalResponse run_on_task(const ApiRequest& request, const AutoFixRoutesDeps& deps, Start start, const char* failure) {
    auto_fix::Problem problem;
    problem.error_task_id = request.param("id");
    const auto rows = deps.database->with([&problem](db::Database& db) {
        return db.all("SELECT et.summary, et.log_excerpt, s.code FROM error_tasks et LEFT JOIN service_instances si ON si.id = et.service_instance_id "
                      "LEFT JOIN services s ON s.id = si.service_id WHERE et.id = ?1 LIMIT 1", {problem.error_task_id});
    });
    if (rows.empty()) return refused("not_found", 404);
    const std::string code = db::as_text(rows[0][2]).value_or("");
    if (code.empty()) return refused("no_service", 400);
    const auto catalog = deps.catalog->get();
    const Json* service = find_service(*catalog, code);
    if (service == nullptr) return refused("service_not_in_catalog", 400);
    const Json* settings = fields::member(*service, "auto_fix");
    if (settings == nullptr || !fields::is_true(*settings, "enabled")) return refused("auto_fix_disabled", 400);
    problem.service = *service;
    problem.triggered_by = request.http.header("x-excubitor-actor").value_or("manual");
    problem.summary = db::as_text(rows[0][0]).value_or("");
    problem.log_excerpt = db::as_text(rows[0][1]).value_or("");
    try {
        const auto end = (deps.runner->*start)(problem);
        return json_response(Json{{"ok", true}, {"runId", end.run_id}, {"state", end.state}});
    } catch (const auto_fix::CheckoutDirty& error) {
        return json_response(Json{{"error", "checkout_dirty"}, {"message", error.what()}}, 409);
    } catch (const auto_fix::InFlight& error) {
        return json_response(Json{{"error", "already_running"}, {"message", error.what()}}, 409);
    } catch (const std::exception& error) {
        return json_response(Json{{"error", failure}, {"message", error.what()}}, 500);
    }
}

} // namespace

void add_auto_fix_routes(ApiRouter& router, const AutoFixRoutesDeps& deps) {
    router.add("GET", "/api/v1/auto-fix/runs", [deps](const ApiRequest& request) {
        const std::string task = request.query_value("error_task_id").value_or("");
        Json runs = deps.database->with([&task](db::Database& db) {
            return db.objects("SELECT * FROM auto_fix_runs WHERE ?1 IS NULL OR error_task_id = ?1 ORDER BY created_at DESC LIMIT 50",
                              {task.empty() ? db::Value{} : db::Value{task}});
        });
        return json_response(Json{{"runs", std::move(runs)}});
    });
    router.add("POST", "/api/v1/error-tasks/:id/auto-fix", [deps](const ApiRequest& request) {
        return run_on_task(request, deps, &auto_fix::RepairRunner::fix, "auto_fix_failed");
    });
    router.add("POST", "/api/v1/error-tasks/:id/investigate", [deps](const ApiRequest& request) {
        return run_on_task(request, deps, &auto_fix::RepairRunner::investigate, "investigate_failed");
    });
}

} // namespace excubitor::backend
