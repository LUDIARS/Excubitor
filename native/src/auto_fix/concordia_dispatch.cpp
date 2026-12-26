// Domain: auto-fix
#include "auto_fix/concordia_dispatch.hpp"

#include "backend/catalog_state.hpp"
#include "common/json_fields.hpp"

#include <boost/regex.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace excubitor::auto_fix {
namespace {

using lapilli::Json;
using lapilli::text::js_slice;
using lapilli::text::js_trim;

constexpr long long kStuckAfterMs = 60'000;
constexpr long long kFreshMs = 10 * 60'000;

constexpr const char* kPending =
    "SELECT et.id, et.severity, et.summary, et.log_excerpt, s.code FROM error_tasks et "
    "JOIN service_instances si ON si.id = et.service_instance_id JOIN services s ON s.id = si.service_id "
    "WHERE et.state IN ('open', 'ack', 'snoozed') AND ("
    "(et.auto_fix_state = 'concordia_dispatch_failed' AND COALESCE(et.issue_dispatch_next_at, 0) <= ?1) "
    "OR (et.auto_fix_state = 'concordia_dispatching' AND et.updated_at <= ?2) "
    "OR (et.auto_fix_state IS NULL AND et.severity = 'fatal' AND s.code = 'anatomia') "
    "OR (et.auto_fix_state IS NULL AND s.code = 'anatomia' AND et.first_seen_at >= ?3 "
    "AND (et.log_excerpt LIKE '%fatal%' OR et.log_excerpt LIKE '%crash%' OR et.log_excerpt LIKE '%uncaught%' OR et.log_excerpt LIKE '%unhandled%'))) "
    "ORDER BY et.updated_at ASC LIMIT 20";

/** The note at the end of what is there, once. */
#define EXCUBITOR_NOTE "note = CASE WHEN note IS NULL OR note = '' THEN ?1 WHEN note = ?1 OR substr(note, -length(?1) - 1) = char(10) || ?1 THEN note ELSE note || char(10) || ?1 END"

std::string words_of(const std::exception& error) {
    const auto* failure = dynamic_cast<const lapilli::http::FetchError*>(&error);
    if (failure == nullptr) return error.what();
    return failure->kind() == lapilli::http::FetchErrorKind::timeout ? "The operation was aborted due to timeout" : std::string("fetch failed: ") + error.what();
}

std::string truncated(const std::string& text, long long most) {
    return lapilli::text::js_length(text) <= static_cast<std::size_t>(most) ? text : js_slice(text, 0, most) + "...(truncated)";
}

std::string triggered_by(const std::string& task_id) { return "excubitor:error-task:" + task_id; }

std::string or_default(const env::Reader& env, const char* name, const char* fallback) {
    const std::string value = env.get(name).value_or("");
    return value.empty() ? fallback : value;
}

} // namespace

bool is_anatomia_crash(const Crash& crash) {
    if (fields::text_or_empty(crash.service, "code") != "anatomia") return false;
    static const boost::regex kCrash(R"(\[anatomia-crash\]|\b(?:fatal|crash|uncaught|unhandled)\b)", boost::regex::perl | boost::regex::icase);
    return boost::regex_search(crash.severity + "\n" + crash.summary + "\n" + crash.log_excerpt, kCrash);
}

Json invoke_body(const Crash& crash, const env::Reader& env) {
    const std::string repository = js_trim(fields::text_or_empty(crash.service, "cwd"));
    if (repository.empty()) throw std::runtime_error("Anatomia service has no cwd; cannot delegate fix task");
    const std::string excerpt = js_trim(crash.log_excerpt);
    Json args = Json::object();
    args["target_repo"] = repository;
    args["description"] = "Excubitor opened error_task " + crash.error_task_id + " for an Anatomia crash.\nService: " + fields::text_or_empty(crash.service, "code") + " (" +
                          fields::text_or_empty(crash.service, "name") + ")\nSeverity: " + crash.severity + "\nSource: log\nSummary: " + js_trim(crash.summary);
    args["reproduce_steps"] =
        "1. Inspect the Vg logs for [anatomia-crash] near the error_task timestamp.\n"
        "2. Reproduce the failing Anatomia command or web request from the surrounding logs.\n"
        "3. Fix the root cause in Anatomia, then run the relevant unit tests and typecheck.\n"
        "\n"
        "Log excerpt:\n" + (excerpt.empty() ? std::string("(no excerpt)") : js_slice(excerpt, 0, 4000));
    Json body = Json::object();
    body["call_name"] = or_default(env, "EXCUBITOR_CONCORDIA_CRASH_TEMPLATE", "fix-bug");
    body["args"] = std::move(args);
    body["cwd"] = repository;
    body["branch"] = "fix/anatomia-crash-" + js_slice(crash.error_task_id, 0, 8);
    body["worktree"] = true;
    body["triggered_by"] = triggered_by(crash.error_task_id);
    body["spawn"] = env.get("EXCUBITOR_CONCORDIA_CRASH_SPAWN") != std::optional<std::string>("0");
    return body;
}

lapilli::http::ClientRequest ConcordiaDispatcher::request(const std::string& path) const {
    std::string base = or_default(*deps_.env, "EXCUBITOR_CONCORDIA_URL", "http://127.0.0.1:11111");
    if (base.back() != '/') base += '/';
    const auto parsed = lapilli::url::parse(base);
    const auto url = parsed ? parsed->resolve(path) : std::nullopt;
    if (!url) throw std::runtime_error("Invalid URL");
    const double timeout = lapilli::js_math::js_to_number(deps_.env->get("EXCUBITOR_CONCORDIA_TIMEOUT_MS").value_or("10000"));
    lapilli::http::ClientRequest request;
    request.url = url->href();
    request.redirect = lapilli::http::RedirectMode::follow;
    request.max_redirects = 20;
    request.timeout = std::chrono::milliseconds(std::isfinite(timeout) && timeout > 0 ? static_cast<long long>(timeout) : 10000);
    request.user_agent = "excubitor-backend";
    return request;
}

void ConcordiaDispatcher::mark(const std::string& task_id, const std::string& state, const std::string& note, const std::optional<std::string>& run_id) {
    deps_.database->with([&](db::Database& db) {
        db.run("UPDATE error_tasks SET auto_fix_state = ?2, auto_fix_run_id = ?3, "
               "issue_dispatch_attempts = issue_dispatch_attempts + (?2 = 'concordia_dispatching'), issue_dispatch_next_at = NULL, " EXCUBITOR_NOTE
               ", updated_at = unixepoch() * 1000 WHERE id = ?4",
               {note, state, run_id ? db::Value{*run_id} : db::Value{}, task_id});
    });
}

void ConcordiaDispatcher::mark_failure(const std::string& task_id, const std::string& note) {
    const long long now = deps_.now_ms();
    deps_.database->with([&](db::Database& db) {
        const auto rows = db.all("SELECT issue_dispatch_attempts FROM error_tasks WHERE id = ?1", {task_id});
        const long long attempts = std::max<long long>(1, rows.empty() ? 1 : db::as_integer(rows[0][0]).value_or(1));
        const long long wait = std::min<long long>(5 * 60'000, 10'000LL << std::min<long long>(5, attempts - 1));
        db.run("UPDATE error_tasks SET auto_fix_state = 'concordia_dispatch_failed', issue_dispatch_next_at = ?2, " EXCUBITOR_NOTE
               ", updated_at = unixepoch() * 1000 WHERE id = ?3",
               {note, static_cast<std::int64_t>(now + wait), task_id});
    });
}

bool ConcordiaDispatcher::dispatch(const Crash& crash) {
    if (deps_.env->get("EXCUBITOR_CONCORDIA_CRASH_WORKFLOW") == std::optional<std::string>("0") || !is_anatomia_crash(crash)) return false;
    try {
        const Json body = invoke_body(crash, *deps_.env);
        mark(crash.error_task_id, "concordia_dispatching", "dispatching crash fix task to Concordia", std::nullopt);
        auto call = request("/v1/delegation/invoke");
        call.method = "POST";
        call.headers.emplace_back("content-type", "application/json");
        call.body = lapilli::json::stringify(body);
        const auto answer = deps_.fetch(call);
        if (!answer.ok()) throw std::runtime_error("Concordia dispatch failed HTTP " + std::to_string(answer.status) + ": " + truncated(lapilli::text::sanitize_utf8(answer.body), 1000));
        const auto payload = lapilli::json::try_parse(answer.body);
        const auto* run = payload ? fields::member(*payload, "run") : nullptr;
        const auto run_id = run ? fields::text(*run, "id") : std::nullopt;
        mark(crash.error_task_id, "delegated_concordia", "Concordia " + fields::text_or_empty(body, "call_name") + " delegated" + (run_id && !run_id->empty() ? " run=" + *run_id : ""), run_id);
        deps_.log(30, "delegated crash fix to Concordia", Json{{"errorTaskId", crash.error_task_id}, {"runId", run_id ? Json(*run_id) : Json(nullptr)}});
        return true;
    } catch (const db::SqliteError&) {
        throw;
    } catch (const std::exception& error) {
        const std::string words = words_of(error);
        mark_failure(crash.error_task_id, words);
        deps_.log(40, "Concordia dispatch failed", Json{{"errorTaskId", crash.error_task_id}, {"err", words}});
        return false;
    }
}

ConcordiaDispatcher::Known ConcordiaDispatcher::reconcile(const std::string& task_id) {
    std::string failure;
    try {
        const auto answer = deps_.fetch(request("/v1/delegation/runs?limit=500"));
        const auto payload = answer.ok() ? lapilli::json::try_parse(answer.body) : std::nullopt;
        const auto* runs = payload ? fields::member(*payload, "runs") : nullptr;
        if (!answer.ok()) failure = "Concordia reconciliation failed HTTP " + std::to_string(answer.status);
        else if (runs == nullptr || !runs->is_array()) failure = "Concordia reconciliation returned an invalid response";
        else {
            const std::string wanted = triggered_by(task_id);
            for (const Json& run : *runs) {
                if (fields::text(run, "triggered_by") != wanted) continue;
                const auto run_id = fields::text(run, "id");
                mark(task_id, "delegated_concordia", "reconciled existing Concordia run" + (run_id && !run_id->empty() ? " run=" + *run_id : ""), run_id);
                return Known::found;
            }
            return Known::not_found;
        }
    } catch (const db::SqliteError&) {
        throw;
    } catch (const std::exception& error) {
        failure = "Concordia reconciliation failed: " + words_of(error);
    }
    mark_failure(task_id, failure);
    return Known::unavailable;
}

int ConcordiaDispatcher::retry_pending(const Json& catalog) {
    if (deps_.env->get("EXCUBITOR_CONCORDIA_CRASH_WORKFLOW") == std::optional<std::string>("0")) return 0;
    const std::int64_t now = deps_.now_ms();
    const auto rows = deps_.database->with([now](db::Database& db) { return db.all(kPending, {now, now - kStuckAfterMs, now - kFreshMs}); });
    int completed = 0;
    for (const auto& row : rows) {
        const std::string code = db::as_text(row[4]).value_or("");
        const Json* service = backend::find_service(catalog, code);
        Crash crash{db::as_text(row[0]).value_or(""), service ? *service : Json(nullptr), db::as_text(row[1]).value_or(""), db::as_text(row[2]).value_or(""), db::as_text(row[3]).value_or("")};
        if (service == nullptr) {
            deps_.log(40, "dispatch retry skipped: service missing", Json{{"errorTaskId", crash.error_task_id}, {"code", code}});
            continue;
        }
        if (!is_anatomia_crash(crash)) continue;
        const Known known = reconcile(crash.error_task_id);
        if (known == Known::found || (known == Known::not_found && dispatch(crash))) ++completed;
    }
    return completed;
}

} // namespace excubitor::auto_fix
