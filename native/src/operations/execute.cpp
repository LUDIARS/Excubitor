// Domain: federation
// @spec federation-mesh — 
#include "operations/execute.hpp"

#include "backend/catalog_state.hpp"
#include "backend/service_routes.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "operations/accept.hpp"
#include "operations/git_stash.hpp"
#include "process/git_head.hpp"
#include "process/service_version.hpp"
#include "supervisor/supervisor_version.hpp"

#include <lapilli/text.hpp>

namespace excubitor::operations {
namespace {

using update::output_tail;

std::vector<StepResult> fetch_latest(const Job& job, const std::string& repo_dir, const std::string& branch, const std::optional<std::string>& repository,
                                     const ExecuteDeps& deps) {
    if (job.operation.source != "mesh") return deps.steps->fast_forward(repo_dir, branch, *job.progress);
    if (!job.requester) return {{"mesh_source", false, "取得元が mesh ですが依頼元の拠点がありません (他拠点からの依頼でだけ使えます)"}};
    if (!repository || repository->empty()) return {{"mesh_source", false, "catalog に repo が無いため依頼元の checkout を特定できません"}};
    return fast_forward_from_mesh(*job.requester, *repository, repo_dir, branch, deps.mesh, *job.progress);
}

/** `work` once there is a place for a build. */
std::optional<StepResult> build_step(const Job& job, const ExecuteDeps& deps, const std::function<std::optional<StepResult>()>& work) {
    const auto place = deps.slots->build(job.stopping);
    job.progress->enter("build");
    return place ? work() : StepResult{"build", false, "Excubitor が止まるため、ビルドを始めませんでした"};
}

/** Services, one request each. */
class ServiceWork {
public:
    ServiceWork(const Job& job, const Json& service, const ExecuteDeps& deps)
        : job_(job), service_(service), deps_(deps), code_(fields::text_or_empty(service, "code")) {}

    Outcome run() const {
        const std::string& action = job_.operation.action;
        if (action == "start" || action == "stop" || action == "restart") return control("control", action);
        if (action == "reflect") return reflect();
        return update(action == "deploy");
    }

private:
    Outcome control(const std::string& unit, const std::string& action, bool built = false) const {
        job_.progress->enter(unit);
        if (const auto done = job_.progress->control({code_, action, job_.actor, built})) {
            const auto bad = job_.record_all({*done});
            return bad ? Outcome::failed_at(*bad) : Outcome{};
        }
        const Json result = deps_.control->control(code_, action, job_.actor, built);
        const bool ok = fields::is_true(result, "ok");
        const std::string out = fields::text_or_empty(result, "stdout");
        const std::string err = fields::text_or_empty(result, "stderr");
        const auto bad = job_.record_all({{action, ok, output_tail(ok || err.empty() ? out : err)}});
        return bad ? Outcome::failed_at(*bad) : Outcome{};
    }

    [[nodiscard]] bool running() const {
        return deps_.database->with([&](db::Database& db) { return update::current_state(db, code_); }) == "running";
    }

    Outcome left_stopped() const {
        job_.record({"restart", true, "未起動のため再起動しない"});
        return {};
    }

    Outcome update(bool deploy) const {
        job_.progress->enter("check");
        if (!update::is_checkout_target(code_)) {
            return Outcome::failed_at(*job_.record_all({{"check", false, code_ + " は checkout から更新しないサービスです"}}));
        }
        const auto check = deps_.steps->check_ready(service_);
        if (!check.ready) return Outcome::failed_at(*job_.record_all({check.failure}));
        job_.progress->result("branch", check.ready->branch);
        job_.progress->result("gitHash", fields::or_null(process::read_head_hash(check.ready->repo_dir)));
        if (deploy) {
            if (const auto needed = update::UpdateSteps::packages_needed(service_, check.ready->work_dir)) return Outcome::failed_at(*job_.record_all({*needed}));
        }
        const auto pulled = fetch_latest(job_, check.ready->repo_dir, check.ready->branch, fields::text(service_, "repo"), deps_);
        if (const auto bad = job_.record_all(pulled)) return Outcome::failed_at(*bad);
        if (!deploy) return {};
        if (const auto built = build_step(job_, deps_, [&] { return deps_.steps->build(service_, check.ready->repo_dir, true); })) {
            if (const auto bad = job_.record_all({*built})) return Outcome::failed_at(*bad);
        }
        return running() ? control("restart", "restart", update::build_is_the_one_of_start(service_)) : left_stopped();
    }

    Outcome reflect() const {
        job_.progress->enter("check");
        if (!update::is_checkout_target(code_)) {
            return Outcome::failed_at(*job_.record_all({{"check", false, code_ + " は checkout から作り直さないサービスです"}}));
        }
        const auto dir = update::repo_dir_of(service_);
        if (!dir) {
            job_.progress->step({"repo", false, ""});
            return Outcome::failed("repo: このサービスには checkout がありません");
        }
        job_.progress->result("gitHash", fields::or_null(process::read_head_hash(*dir)));
        const auto built = build_step(job_, deps_, [&] { return deps_.steps->build(service_, *dir, true); });
        if (const auto bad = job_.record_all({built ? *built : StepResult{"build", true, "ビルド対象なし"}})) return Outcome::failed_at(*bad);
        if (!running()) return left_stopped();
        // A service that does not say its version may well be behind.
        if (runs_what_is_on_disk()) {
            job_.record({"restart", true, "走っている版がディスクと一致しているため再起動しない"});
            return {};
        }
        return control("restart", "restart", update::build_is_the_one_of_start(service_));
    }

    [[nodiscard]] bool runs_what_is_on_disk() const {
        const auto rows = deps_.database->with([&](db::Database& db) {
            return db.all("SELECT si.reported_version FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?1 LIMIT 1", {code_});
        });
        const auto reported = rows.empty() ? std::nullopt : db::as_text(rows[0][0]);
        return backend::reconcile_status(process::service_runtime_version(service_), reported) == "match";
    }

    const Job& job_;
    const Json& service_;
    const ExecuteDeps& deps_;
    std::string code_;
};

/** Excubitor itself. */
class SelfWork {
public:
    /** `own`: this service in the catalog. */
    SelfWork(const Job& job, SelfCheckout self, const Json& own, const ExecuteDeps& deps) : job_(job), self_(std::move(self)), own_(own), deps_(deps) {}

    Outcome run() const {
        const std::string& action = job_.operation.action;
        if (action == "restart") return restart();
        if (action == "reflect") return reflect();
        if (action == "update" || action == "deploy") return update(action == "deploy");
        return Outcome::failed("action " + action + " は Excubitor 自身には使えません");
    }

private:
    [[nodiscard]] process::GitHead head() const { return process::read_head(process::locate_git_checkout(self_.dir), self_.dir); }
    /** Without a build command the programs would stay the old ones, and a restart would show the new checkout's version all the same. */
    [[nodiscard]] std::optional<StepResult> not_built_here() const {
        if (!fields::text_or_empty(own_, "build_command").empty()) return std::nullopt;
        return StepResult{"build", false, "catalog の excubitor に build_command が無いため、この拠点では自分を作り直せません (配った実行ファイルに入れ替えてください)"};
    }

    std::optional<StepResult> build() const {
        const auto built = build_step(job_, deps_, [&] { return deps_.steps->build(own_, self_.dir, true); });
        return job_.record_all({built ? *built : StepResult{"build", true, "ビルド対象なし"}});
    }

    Outcome restart() const {
        job_.progress->enter("restart-backend");
        const auto hash = head().hash;
        // Written first: the answer may already be this process's end.
        Json meta = job_.operation.meta;
        meta["expected_hash"] = fields::or_null(hash);
        deps_.store->mark_restarting(job_.operation.id, meta);
        const auto refused = request_self_restart(*deps_.control, job_.actor);
        const StepResult asked{"restart_requested", !refused,
                               refused ? *refused : "supervisor が再起動を受理 (期待する版 " + hash.value_or("unknown") + ")"};
        job_.record(asked);
        return refused ? Outcome::failed_at(asked) : Outcome{true, std::nullopt};
    }

    Outcome reflect() const {
        job_.progress->enter("check");
        const auto now = head();
        job_.progress->result("gitHash", fields::or_null(now.hash));
        const auto supervisor = supervisor::read_supervisor_version(self_.dir);
        if (now.hash && now.hash == deps_.boot_hash && supervisor && supervisor->hash == now.hash) {
            job_.record({"reflect", true, "走っている版 (" + *deps_.boot_hash + ") がディスクと同じため何もしない"});
            return {};
        }
        if (const auto refused = not_built_here()) return Outcome::failed_at(*job_.record_all({*refused}));
        const auto bad = build();
        return bad ? Outcome::failed_at(*bad) : restart();
    }

    Outcome update(bool deploy) const {
        const auto stop_at = [this](const StepResult& step) { return Outcome::failed_at(*job_.record_all({step})); };
        job_.progress->enter("check");
        if (const auto refused = deploy ? not_built_here() : std::nullopt) return stop_at(*refused);
        const auto status = deps_.exec("git", update::dirty_status_args(), self_.dir, std::chrono::seconds(5), false);
        if (!status.ok) return stop_at({"dirty_check", false, "git の状態を確認できません"});
        if (!lapilli::text::js_trim(status.stdout_text).empty()) {
            return stop_at({"dirty_check", false, "未コミット変更があるため中断 (手動で commit/stash してください)"});
        }
        const auto now = head();
        if (!now.branch || now.branch->empty() || now.branch == "HEAD") return stop_at({"branch", false, "ブランチを特定できません"});
        job_.progress->result("branch", *now.branch);
        job_.progress->result("gitHash", fields::or_null(now.hash));
        if (const auto bad = job_.record_all(fetch_latest(job_, self_.dir, *now.branch, self_.repository, deps_))) return Outcome::failed_at(*bad);
        if (!deploy) return {};
        const auto bad = build();
        return bad ? Outcome::failed_at(*bad) : restart();
    }

    const Job& job_;
    SelfCheckout self_;
    const Json& own_;
    const ExecuteDeps& deps_;
};

Outcome stash(const Job& job, const Json& catalog, const Json* service, const ExecuteDeps& deps) {
    const auto dir = job.operation.target.self ? std::optional(self_checkout(catalog, deps.root).dir)
                     : service != nullptr      ? update::repo_dir_of(*service)
                                               : std::nullopt;
    job.progress->enter("stash");
    if (!dir) return Outcome::failed("stash: 対象サービスの git checkout がありません");
    const auto steps = stash_working_tree(*dir, job.operation.id, deps.workspace_root, deps.exec);
    constexpr std::string_view kCommit = "stash commit ";
    if (const std::string& detail = steps.front().detail; detail.starts_with(kCommit)) job.progress->result("commit", detail.substr(kCommit.size(), detail.find(';') - kCommit.size()));
    const auto bad = job.record_all(steps);
    return bad ? Outcome::failed_at(*bad) : Outcome{};
}

Outcome service_update(const Job& job, const Json& service, const ExecuteDeps& deps) {
    const Json& meta = job.operation.meta;
    const update::ApplyOptions options{fields::boolean(meta, "install").value_or(true), fields::boolean(meta, "restart").value_or(true)};
    const Json done = update::run_update(service, fields::text(meta, "actor").value_or(job.actor), options, deps.apply, *job.progress);
    for (const Json& step : done["steps"]) {
        // The progress has seen them.
        deps.store->append_step(job.operation.id, {step["step"], step["ok"], step["detail"]});
        if (step["ok"] == false) return Outcome::failed_at({step["step"], false, step["detail"]});
    }
    return {};
}

} // namespace

std::optional<std::string> request_self_restart(const local_control::ServiceAdapter& control, const std::string& actor) {
    try {
        local_control::RequestInput input;
        input.target = local_control::Target::excubitor();
        input.action = "restart";
        input.actor = actor;
        const Json response = control.request(input);
        if (fields::is_true(response, "ok")) return std::nullopt;
        return local_control::error_message_of(response).value_or("restart rejected");
    } catch (const std::exception& error) {
        return error.what();
    }
}

update::Occupancy occupancy_of(const Record& operation, const Json& catalog, const std::string& ars_root) {
    if (operation.target.self) return {{}, true};
    // A stop leaves the checkout alone, and what Revisor asks to be built has a folder of its own.
    const bool own_only = operation.action == "stop" || operation.action == kBuildAction || operation.action == kConcordiaSiteAction;
    const Json* service = own_only ? nullptr : backend::find_service(catalog, operation.target.code);
    auto out = service != nullptr ? update::occupancy_of(*service) : update::Occupancy{};
    out.keys.insert("service:" + operation.target.code);
    if (const Json* options = fields::member(operation.meta, "bootstrap")) {
        const std::string repository = fields::text_or_empty(*options, "repository");
        if (is_bootstrap_repository(repository)) out.keys.insert("checkout:" + node_path::join(ars_root, bootstrap_checkout_name(repository)));
    }
    return out;
}

Outcome execute(const Job& job, const ExecuteDeps& deps) {
    const auto catalog = deps.catalog();
    const Record& operation = job.operation;
    const std::string& action = operation.action;
    const Json* service = operation.target.self ? nullptr : backend::find_service(*catalog, operation.target.code);
    if (action == kBuildAction) return deps.build(job, *catalog);
    if (action == "stash") return stash(job, *catalog, service, deps);
    if (operation.target.self) {
        const Json* own = backend::find_service(*catalog, kSelfService);
        const Json none = Json::object();
        return SelfWork(job, self_checkout(*catalog, deps.root), own == nullptr ? none : *own, deps).run();
    }
    if (action == "bootstrap" || action == "data-export" || action == "data-import") return bootstrap::run(job, service, deps.bootstrap);
    if (action == kConcordiaSiteAction) return set_concordia_site(job, service, deps.concordia);
    if (service == nullptr) return Outcome::failed("service " + operation.target.code + " は catalog にありません");
    if (action == kServiceUpdateAction) return service_update(job, *service, deps);
    return ServiceWork(job, *service, deps).run();
}

} // namespace excubitor::operations
