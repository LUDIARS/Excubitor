// Domain: update
// @spec Excubitor service update
#include "update/apply.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"

namespace excubitor::update {
namespace {

std::vector<StepResult> run_steps(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps) {
    const std::string code = fields::text_or_empty(service, "code");
    std::vector<StepResult> steps;
    const auto check = deps.steps->check_ready(service);
    if (!check.ready) return {check.failure};
    for (auto& step : deps.steps->fast_forward(check.ready->repo_dir, check.ready->branch)) steps.push_back(std::move(step));
    if (!steps.back().ok) return steps;
    if (options.install) {
        if (auto npm = deps.steps->install(check.ready->work_dir)) steps.push_back(std::move(*npm));
        if (!steps.back().ok) return steps;
    }
    // A native product shows nothing new until its executable is built again.
    if (auto build = deps.steps->build(service, check.ready->repo_dir, false)) steps.push_back(std::move(*build));
    if (!steps.back().ok) return steps;
    const bool running = deps.database->with([&](db::Database& db) { return current_state(db, code); }) == "running";
    if (!options.restart || !running) {
        steps.push_back({"restart", true, running ? "skipped (restart=false)" : "未起動のため restart 不要"});
        return steps;
    }
    const Json result = deps.control->control(code, "restart", actor, build_is_the_one_of_start(service));
    steps.push_back({"restart", fields::is_true(result, "ok"), output_tail(fields::text_or_empty(result, "stdout") + fields::text_or_empty(result, "stderr"))});
    return steps;
}

} // namespace

std::optional<std::string> current_state(db::Database& database, const std::string& code) {
    const auto rows = database.all(
        "SELECT si.state FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?1 LIMIT 1", {code});
    return rows.empty() ? std::nullopt : db::as_text(rows[0][0]);
}

Json apply_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps) {
    const std::string code = fields::text_or_empty(service, "code");
    const std::string id = deps.new_id();
    const auto store = [&](const auto& work) { return deps.database->with([&](db::Database& db) { return work(db); }); };
    if (!store([&](db::Database& db) { return daily::DailyStore(db).begin_manual_update(id); })) {
        return Json{{"code", code}, {"ok", false}, {"steps", steps_json({{"busy", false, "Daily update is active"}})}};
    }
    struct Slot {
        std::function<void()> release;
        ~Slot() {
            try {
                release();
            } catch (const std::exception&) {
                // The supervisor clears a slot left behind at its next boot.
            }
        }
    } slot{[&] { store([&](db::Database& db) { daily::DailyStore(db).end_manual_update(id); return true; }); }};
    const auto steps = run_steps(service, actor, options, deps);
    const bool ok = steps.back().ok;
    store([&](db::Database& db) {
        return db.run("INSERT INTO audit_log (actor, action, target_type, target_id, payload) VALUES (?1, 'service.update', 'service', ?2, ?3)",
                      {actor, code, lapilli::json::stringify(Json{{"ok", ok}, {"steps", steps_json(steps)}})});
    });
    return Json{{"code", code}, {"ok", ok}, {"steps", steps_json(steps)}};
}

} // namespace excubitor::update
