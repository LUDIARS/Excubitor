// Domain: update
// @spec Excubitor service update
#include "update/apply.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"
#include "process/git_head.hpp"

namespace excubitor::update {
namespace {

std::vector<StepResult> run_steps(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps, Progress& progress) {
    const std::string code = fields::text_or_empty(service, "code");
    std::vector<StepResult> steps;
    // False once a step failed: the rest is not done.
    const auto add = [&](std::optional<StepResult> step) {
        if (!step) return true;
        progress.step(*step);
        steps.push_back(std::move(*step));
        return steps.back().ok;
    };
    progress.enter("check");
    const auto check = deps.steps->check_ready(service);
    if (!check.ready) {
        add(check.failure);
        return steps;
    }
    progress.result("branch", check.ready->branch);
    progress.result("gitHash", fields::or_null(process::read_head_hash(check.ready->repo_dir)));
    for (auto& step : deps.steps->fast_forward(check.ready->repo_dir, check.ready->branch, progress)) {
        if (!add(std::move(step))) return steps;
    }
    if (options.install) {
        progress.enter("install");
        if (!add(deps.steps->install(check.ready->work_dir))) return steps;
    }
    {
        const auto place = deps.slots->build();
        progress.enter("build");
        // A native product shows nothing new until its executable is built again.
        if (!add(deps.steps->build(service, check.ready->repo_dir, false))) return steps;
    }
    const bool running = deps.database->with([&](db::Database& db) { return current_state(db, code); }) == "running";
    if (!options.restart || !running) {
        add(StepResult{"restart", true, running ? "skipped (restart=false)" : "未起動のため restart 不要"});
        return steps;
    }
    progress.enter("restart");
    const Control control{code, "restart", actor, build_is_the_one_of_start(service)};
    auto done = progress.control(control);
    if (!done) {
        const Json result = deps.control->control(code, control.action, actor, control.built);
        done = StepResult{"restart", fields::is_true(result, "ok"), output_tail(fields::text_or_empty(result, "stdout") + fields::text_or_empty(result, "stderr"))};
    }
    add(std::move(done));
    return steps;
}

} // namespace

std::optional<std::string> current_state(db::Database& database, const std::string& code) {
    const auto rows = database.all(
        "SELECT si.state FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?1 LIMIT 1", {code});
    return rows.empty() ? std::nullopt : db::as_text(rows[0][0]);
}

Occupancy occupancy_of(const Json& service) {
    Occupancy out{{"service:" + fields::text_or_empty(service, "code")}, false};
    const auto dir = repo_dir_of(service);
    if (const auto checkout = dir ? process::locate_git_checkout(*dir) : std::nullopt) out.keys.insert("checkout:" + checkout->worktree_root);
    return out;
}

Json run_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps, Progress& progress) {
    const std::string code = fields::text_or_empty(service, "code");
    const auto steps = run_steps(service, actor, options, deps, progress);
    const bool ok = steps.back().ok;
    deps.database->with([&](db::Database& db) {
        return db.run("INSERT INTO audit_log (actor, action, target_type, target_id, payload) VALUES (?1, 'service.update', 'service', ?2, ?3)",
                      {actor, code, lapilli::json::stringify(Json{{"ok", ok}, {"steps", steps_json(steps)}})});
    });
    return Json{{"code", code}, {"ok", ok}, {"steps", steps_json(steps)}};
}

Json apply_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps) {
    const std::string id = deps.new_id();
    const auto refused = [&](const char* detail) {
        return Json{{"code", fields::text_or_empty(service, "code")}, {"ok", false}, {"steps", steps_json({{"busy", false, detail}})}};
    };
    const auto code = fields::text_or_empty(service, "code");
    if (code.empty() || code == "concordia" || code == "excubitor" || code == "redis-local")
        return refused("Not a checkout update target");
    const auto place = deps.slots->take(occupancy_of(service));
    if (!place) return refused("Another operation is under way on this service or its checkout");
    const auto store = [&](const auto& work) { return deps.database->with([&](db::Database& db) { return work(db); }); };
    if (!store([&](db::Database& db) {
        db.exec("BEGIN IMMEDIATE");
        try {
            const bool available = db.all("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1").empty();
            if (available) db.run("INSERT INTO daily_manual_updates(id) VALUES(?)", {id});
            db.exec("COMMIT");
            return available;
        } catch (...) { db.exec("ROLLBACK"); throw; }
    })) return refused("Daily update is active");
    struct Slot {
        std::function<void()> release;
        ~Slot() {
            try {
                release();
            } catch (const std::exception&) {
                // The supervisor clears a slot left behind at its next boot.
            }
        }
    } slot{[&] { store([&](db::Database& db) { db.run("DELETE FROM daily_manual_updates WHERE id=?", {id}); return true; }); }};
    return run_update(service, actor, options, deps, Progress::none());
}

} // namespace excubitor::update
