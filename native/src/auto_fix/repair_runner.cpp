// Domain: auto-fix
#include "auto_fix/repair_runner.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::auto_fix {
namespace {

using lapilli::Json;
using lapilli::text::js_slice;
using lapilli::text::js_trim;

/** A push or `gh pr create` waits for the network; Node set no end at all. */
constexpr std::chrono::minutes kCommandTimeout{10};
constexpr long long kVerifyMs = 90'000;
constexpr std::chrono::seconds kVerifyPause{3};

std::string joined(const std::vector<std::string>& parts, const char* separator) {
    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i) text += (i == 0 ? "" : separator) + parts[i];
    return text;
}

bool enabled(const Json& service) {
    const auto* fix = fields::member(service, "auto_fix");
    return fix != nullptr && fields::is_true(*fix, "enabled");
}

} // namespace

bool answers_ok(const std::string& url, const std::atomic<bool>* cancel) {
    lapilli::http::ClientRequest request;
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::follow;
    request.max_redirects = 20;
    request.timeout = std::chrono::seconds(3);
    request.connect_timeout = request.timeout;
    request.user_agent = "excubitor-backend";
    request.cancel = cancel;
    int status = 0;
    request.on_head = [&status](const lapilli::http::ClientResponse& head) { status = head.status; };
    request.on_chunk = [](std::string_view) { return false; };
    try {
        lapilli::http::fetch(request);
    } catch (const lapilli::http::FetchError&) {
        // The head has decided; without one there was no answer.
    }
    return status >= 200 && status <= 299;
}

std::optional<std::string> working_directory(const Json& service) {
    const auto* fix = fields::member(service, "auto_fix");
    if (fix != nullptr) {
        if (auto given = fields::text(*fix, "working_dir"); given && !given->empty()) return given;
    }
    if (auto cwd = fields::text(service, "cwd"); cwd && !cwd->empty()) return cwd;
    const std::string compose = fields::text_or_empty(service, "compose_file");
    return compose.empty() ? std::nullopt : std::optional<std::string>(node_path::dirname(compose));
}

/** A service's place among the runs of one kind. */
struct RepairRunner::Turn {
    Turn(std::mutex& mutex, std::set<std::string>& running, std::string code, const char* refusal) : mutex_(mutex), running_(running), code_(std::move(code)) {
        std::lock_guard lock(mutex_);
        if (!running_.insert(code_).second) throw std::runtime_error(refusal);
    }
    ~Turn() {
        std::lock_guard lock(mutex_);
        running_.erase(code_);
    }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;

private:
    std::mutex& mutex_;
    std::set<std::string>& running_;
    std::string code_;
};

std::string RepairRunner::command(const std::string& program, const std::vector<std::string>& args, const std::string& cwd) const {
    const auto done = deps_.exec(program, args, cwd, kCommandTimeout, false);
    if (done.ok) return done.stdout_text;
    const std::string words = js_slice(js_trim(done.stderr_text), -200);
    if (!done.code) throw std::runtime_error(words);
    throw std::runtime_error(program + " " + joined(args, " ") + " exit " + std::to_string(*done.code) + ": " + words);
}

std::string RepairRunner::git(const std::vector<std::string>& args, const std::string& cwd) const { return command("git", args, cwd); }

void RepairRunner::set(const std::string& run_id, const std::string& assignments, std::vector<db::Value> values) const {
    values.emplace_back(run_id);
    const std::string id = "?" + std::to_string(values.size());
    deps_.database->with([&](db::Database& db) { db.run("UPDATE auto_fix_runs SET " + assignments + " WHERE id = " + id, values); });
}

void RepairRunner::end_failed(const std::string& run_id, const std::string& error) const {
    set(run_id, "state = 'failed', error_message = ?1, finished_at = unixepoch() * 1000", {error});
}

void RepairRunner::mark_task(const std::string& task_id, const std::string& state, const std::string& run_id) const {
    deps_.database->with([&](db::Database& db) {
        db.run("UPDATE error_tasks SET auto_fix_state = ?1, auto_fix_run_id = ?2, updated_at = unixepoch() * 1000 WHERE id = ?3", {state, run_id, task_id});
    });
}

std::vector<std::string> RepairRunner::changed_files(const std::string& cwd, const std::string& start) const {
    std::vector<std::string> files;
    const auto add = [&files](const std::vector<std::string>& paths) {
        for (const std::string& path : paths) {
            if (std::find(files.begin(), files.end(), path) == files.end()) files.push_back(path);
        }
    };
    add(status_paths(git({"status", "--porcelain", "-z", "--untracked-files=all"}, cwd)));
    const auto since = [&](const std::string& base) {
        try {
            add(name_paths(git({"diff", "--name-only", "-z", base + "...HEAD"}, cwd)));
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    if (!since("main")) (void)since("master");
    if (!start.empty()) (void)since(start);
    return files;
}

void RepairRunner::publish(const Problem& problem, const std::string& run_id, const std::string& branch, const std::string& cwd) const {
    const std::string code = fields::text_or_empty(problem.service, "code");
    const Json& fix = *fields::member(problem.service, "auto_fix");
    try {
        git({"push", "-u", "origin", branch}, cwd);
        if (!fields::boolean(fix, "create_pr").value_or(true)) return;
        const std::string created = command("gh",
            {"pr", "create", fields::boolean(fix, "pr_draft").value_or(true) ? "--draft" : "--fill", "--title",
             "auto-fix(" + code + "): " + js_slice(problem.summary, 0, 60), "--body",
             "Auto-generated by Excubitor.\n\nerror_task_id: " + problem.error_task_id + "\nrun_id: " + run_id + "\n\n## Error\n\n```\n" +
                 js_slice(problem.log_excerpt, 0, 4000) + "\n```"},
            cwd);
        const std::string answer = js_trim(created);
        for (std::size_t start = 0; start < answer.size();) {
            const std::size_t end = std::min(answer.find('\n', start), answer.size());
            if (answer.compare(start, 4, "http") == 0) {
                set(run_id, "pr_url = ?1", {js_trim(answer.substr(start, end - start))});
                return;
            }
            start = end + 1;
        }
    } catch (const std::exception& error) {
        deps_.log(40, "push or gh pr create failed", Json{{"code", code}, {"err", error.what()}});
    }
}

std::string RepairRunner::verify(const Json& service) const {
    const std::string code = fields::text_or_empty(service, "code");
    const Json restarted = deps_.restart(code);
    if (!fields::is_true(restarted, "ok")) {
        deps_.log(40, "verify restart failed", Json{{"code", code}, {"stderr", fields::text_or_empty(restarted, "stderr")}});
        return "still_crashing";
    }
    const auto* health = fields::member(service, "health");
    const std::string url = health ? fields::text_or_empty(*health, "url") : std::string();
    if (url.empty()) return "not_attempted";
    for (const long long deadline = deps_.now_ms() + kVerifyMs; deps_.now_ms() < deadline;) {
        if (deps_.healthy(url)) return "ok";
        if (!deps_.sleep(kVerifyPause)) break;
    }
    return "health_failed";
}

RunEnd RepairRunner::fix(const Problem& problem) {
    const std::string code = fields::text_or_empty(problem.service, "code");
    const Turn turn(mutex_, fixing_, code, "auto-fix already in flight");
    if (!enabled(problem.service)) throw std::runtime_error("auto_fix not enabled for " + code);
    const auto cwd = working_directory(problem.service);
    if (!cwd) throw std::runtime_error("no working_dir resolvable for " + code);
    const Checkout before = checkout(*cwd);
    if (!before.changes.empty()) throw CheckoutDirty();

    const std::string run_id = deps_.new_id();
    deps_.database->with([&](db::Database& db) {
        db.run("INSERT INTO auto_fix_runs (id, error_task_id, service_code, agent, state, action_type, triggered_by, started_at) "
               "VALUES (?1, ?2, ?3, 'claude-code', 'running', 'fix', ?4, unixepoch() * 1000)",
               {run_id, problem.error_task_id, code, problem.triggered_by});
    });
    mark_task(problem.error_task_id, "running", run_id);
    try {
        const std::string branch = fields::text(*fields::member(problem.service, "auto_fix"), "branch_prefix").value_or("excubitor/auto-fix/") + run_id.substr(0, 8);
        const std::string prompt = repair_prompt(problem, branch);
        set(run_id, "branch = ?1, prompt = ?2", {branch, prompt});
        // Without git's word the checkout may hold somebody's work.
        if (before.head.empty()) throw std::runtime_error("not a git checkout, or git does not answer");
        try {
            git({"switch", "-c", branch}, *cwd);
        } catch (const std::exception& error) {
            deps_.log(40, "git switch failed (maybe branch already exists), continuing", Json{{"code", code}, {"branch", branch}, {"err", error.what()}});
        }

        const CliRun cli = deps_.claude(prompt, *cwd);
        set(run_id, "exit_code = ?1, stdout_tail = ?2, stderr_tail = ?3, state = 'fixed'",
            {static_cast<std::int64_t>(cli.exit_code), js_slice(cli.stdout_text, -4000), js_slice(cli.stderr_text, -4000)});
        if (cli.exit_code != 0) throw std::runtime_error("claude CLI exit " + std::to_string(cli.exit_code) + ": " + js_slice(cli.stderr_text, -500));

        auto unsafe = unsafe_files(changed_files(*cwd, before.head));
        if (!unsafe.empty()) {
            if (unsafe.size() > 10) unsafe.resize(10);
            const std::string reason = "unsafe files in branch (refuse push, escalating to human): " + joined(unsafe, ", ");
            deps_.log(40, reason, Json{{"code", code}, {"runId", run_id}});
            end_failed(run_id, reason);
            mark_task(problem.error_task_id, "awaiting_human", run_id);
            return {run_id, "failed"};
        }

        if (!js_trim(git({"status", "--porcelain"}, *cwd)).empty()) {
            git({"add", "-A"}, *cwd);
            git({"commit", "-m", "auto-fix(" + code + "): " + js_slice(problem.summary, 0, 60) + "\n\nrun-id: " + run_id}, *cwd);
        }
        set(run_id, "commit_hash = ?1", {js_trim(git({"rev-parse", "HEAD"}, *cwd))});
        publish(problem, run_id, branch, *cwd);

        set(run_id, "state = 'verifying'", {});
        const std::string verified = verify(problem.service);
        const std::string state = verified == "ok" ? "succeeded" : "failed";
        set(run_id, "state = ?1, verify_result = ?2, finished_at = unixepoch() * 1000", {state, verified});
        mark_task(problem.error_task_id, state, run_id);
        if (verified == "ok") {
            deps_.database->with([&](db::Database& db) {
                db.run("UPDATE error_tasks SET state = 'resolved', triaged_by = ?1, triaged_at = unixepoch() * 1000 WHERE id = ?2",
                       {"auto-fix:" + run_id, problem.error_task_id});
            });
        }
        return {run_id, state};
    } catch (const std::exception& error) {
        deps_.log(50, "auto-fix failed", Json{{"code", code}, {"runId", run_id}, {"err", error.what()}});
        end_failed(run_id, error.what());
        mark_task(problem.error_task_id, "failed", run_id);
        return {run_id, "failed"};
    }
}

int RepairRunner::end_interrupted() {
    return deps_.database->with([](db::Database& db) {
        db.run("UPDATE error_tasks SET auto_fix_state = 'failed', updated_at = unixepoch() * 1000 WHERE auto_fix_state = 'running' AND auto_fix_run_id IN "
               "(SELECT id FROM auto_fix_runs WHERE state IN ('running', 'fixed', 'verifying'))");
        return db.run("UPDATE auto_fix_runs SET state = 'failed', error_message = 'interrupted: excubitor ended during the run', "
                                       "finished_at = unixepoch() * 1000 WHERE state IN ('running', 'fixed', 'verifying')");
    });
}

RepairRunner::Checkout RepairRunner::checkout(const std::string& cwd) const {
    try {
        return {js_trim(git({"rev-parse", "HEAD"}, cwd)), js_trim(git({"status", "--porcelain"}, cwd))};
    } catch (const std::exception&) {
        // Not a checkout: nothing to compare with.
        return {};
    }
}

std::string RepairRunner::trespass(const std::string& cwd, const Checkout& before, const std::string& run_id) const {
    try {
        const std::string& start = before.head;
        const std::string changed = js_trim(git({"status", "--porcelain"}, cwd));
        const std::string head = js_trim(git({"rev-parse", "HEAD"}, cwd));
        const bool moved = !start.empty() && head != start;
        if (changed == before.changes && !moved) return {};
        deps_.log(40, "investigate run touched the worktree; read-only contract violated, not auto-reverting (user must inspect)",
                  Json{{"runId", run_id}, {"dirty", !changed.empty()}, {"movedHead", moved}});
        return "\n\n⚠ read-only contract violated:\nexpected HEAD: " + (start.empty() ? "(unknown)" : start) + "\ncurrent  HEAD: " + head +
               (changed.empty() ? "" : "\ndirty worktree:\n" + js_slice(changed, 0, 2000));
    } catch (const std::exception& error) {
        deps_.log(40, "the worktree could not be checked after an investigation (ignored)", Json{{"runId", run_id}, {"err", error.what()}});
        return {};
    }
}

RunEnd RepairRunner::investigate(const Problem& problem) {
    const std::string code = fields::text_or_empty(problem.service, "code");
    const Turn turn(mutex_, investigating_, code, "investigation already in flight");
    if (!enabled(problem.service)) throw std::runtime_error("auto_fix not enabled for " + code + " (= investigation gated by same flag)");
    const auto cwd = working_directory(problem.service);
    if (!cwd) throw std::runtime_error("no working_dir resolvable for " + code);

    const std::string run_id = deps_.new_id();
    const std::string prompt = investigation_prompt(problem);
    deps_.database->with([&](db::Database& db) {
        db.run("INSERT INTO auto_fix_runs (id, error_task_id, service_code, agent, state, action_type, triggered_by, started_at, prompt) "
               "VALUES (?1, ?2, ?3, 'claude-code', 'running', 'investigate', ?4, unixepoch() * 1000, ?5)",
               {run_id, problem.error_task_id, code, problem.triggered_by, prompt});
    });
    try {
        const Checkout before = checkout(*cwd);
        const CliRun cli = deps_.claude(prompt, *cwd);
        const std::string note = trespass(*cwd, before, run_id);
        const std::string state = cli.exit_code == 0 ? "succeeded" : "failed";
        set(run_id, "exit_code = ?1, stdout_tail = ?2, stderr_tail = ?3, state = ?4, error_message = ?5, finished_at = unixepoch() * 1000",
            {static_cast<std::int64_t>(cli.exit_code), js_slice(cli.stdout_text, -8000), js_slice(cli.stderr_text, -4000) + note, state,
             cli.exit_code == 0 ? db::Value{} : db::Value{js_slice(cli.stderr_text, -500)}});
        return {run_id, state};
    } catch (const std::exception& error) {
        deps_.log(50, "investigation failed", Json{{"code", code}, {"runId", run_id}, {"err", error.what()}});
        end_failed(run_id, error.what());
        return {run_id, "failed"};
    }
}

} // namespace excubitor::auto_fix
