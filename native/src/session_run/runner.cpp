// Domain: session-run
#include "session_run/runner.hpp"

#include "session_run/answer_text.hpp"

#include <lapilli/crypto.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <exception>
#include <utility>

namespace excubitor::session_run {

using lapilli::Json;
using std::chrono::milliseconds;

namespace {

constexpr const char* kClaimPath = "/v1/session-runs/attempts/claim";
constexpr const char* kReportPath = "/v1/session-runs/attempts/report";
constexpr const char* kFinishPath = "/v1/session-runs/attempts/finish";
constexpr const char* kContractVersion = "cc-session-run/1";
/** A product that was asked to end has this part of the clean-up time to do it itself. */
constexpr int kAskShare = 2;
/** The ledger permits no more than this. */
constexpr milliseconds kLongest{std::chrono::hours(6)};
/** Telling Nexus is a write to its own file; the result must not wait for more. */
constexpr milliseconds kCloseWithin{std::chrono::seconds(10)};

std::string iso(milliseconds at) {
    const auto count = at.count();
    const auto seconds = static_cast<std::time_t>(count / 1000);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    char text[96];
    std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec,
                  static_cast<int>(count % 1000));
    return text;
}

std::string text_of(const Json& object, const char* name) {
    const auto it = object.is_object() ? object.find(name) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}
bool flag_of(const Json& object, const char* name) {
    const auto it = object.is_object() ? object.find(name) : object.end();
    return object.is_object() && it != object.end() && it->is_boolean() && it->get<bool>();
}

/** The answer said no and would say it again; everything else may be asked again. */
bool is_final(int status) { return status == 400 || status == 401 || status == 403 || status == 404 || status == 405 || status == 413; }

/** The work the ledger permitted. */
struct Work {
    bool service = false;
    milliseconds time_limit{0};
    milliseconds clean_up{0};
    Json input = Json::object();
    /** Which step of which workflow run this is, for what the product's own tools record. Empty outside a workflow. */
    lapilli::process::EnvList step;
};

lapilli::process::EnvList step_env(const Json& work) {
    const auto step = work.is_object() ? work.value("workflowAttempt", Json()) : Json();
    const auto attempt = step.is_object() ? step.value("attempt", Json()) : Json();
    if (text_of(step, "workflowRunId").empty() || text_of(step, "nodeId").empty() || !attempt.is_number_integer()) return {};
    return {{"CONCORDIA_WORKFLOW_RUN_ID", text_of(step, "workflowRunId")}, {"CONCORDIA_WORKFLOW_NODE_ID", text_of(step, "nodeId")}, {"CONCORDIA_WORKFLOW_ATTEMPT", std::to_string(attempt.get<long long>())}};
}

enum class Why { product_ended, time_limit, cancelled, refused, runner_stopped };

struct Ending {
    std::string outcome;
    std::string reason;
};

class Attempt {
public:
    Attempt(const Order& order, const ProductEntry& product, const std::string& sha256, const std::string& log_file, const lapilli::process::EnvList& own_env, const RunnerPorts& ports, const RunnerSettings& settings, const std::string& files_dir)
        : order_(order), entry_(product), sha256_(sha256), log_file_(log_file), own_env_(own_env), ports_(ports), settings_(settings), files_dir_(files_dir) {}

    RunnerEnd run() {
        if (!claim()) return RunnerEnd::not_granted;
        std::unique_ptr<Product> product;
        std::string reason;
        try {
            if (ports_.digest(entry_.executable) != sha256_) throw PlanError("the executable changed after the order was accepted");
            ProductStart start{.executable = entry_.executable, .args = make_arguments(entry_, work_.input, files_dir_, ports_.keep_text), .cwd = entry_.cwd, .env = product_env(entry_, own_env_), .log_file = log_file_};
            start.env.insert(start.env.end(), work_.step.begin(), work_.step.end());
            product = ports_.start(start);
        } catch (const PlanError& error) {
            reason = "input_or_executable_refused";
            ports_.log(std::string("not started: ") + error.what());
        } catch (const std::exception& error) {
            reason = "product_did_not_start";
            ports_.log(std::string("not started: ") + error.what());
        }
        if (!product) {
            close_records();
            return finish({"failed", reason}, false, std::nullopt, 0);
        }
        started_at_ = ports_.wall_clock();
        ports_.log("started");
        const auto why = watch(*product);
        const auto exited = product->poll();
        stop(*product, why);
        const auto left = product->end_all(clean_up_left());
        // What is still running could still be judged, and Nexus takes no record after the end.
        if (left == 0) close_records();
        return finish(ending(why, exited), true, exited ? exited->code : std::nullopt, left);
    }

private:
    CcAnswer post(const char* path, const Json& body, const std::string& bearer) const { return ports_.post(path, bearer, lapilli::json::stringify(body)); }

    void wait(milliseconds& pause) const {
        for (auto left = pause; left > milliseconds(0) && !ports_.stopping(); left -= settings_.look_every) ports_.sleep(std::min(left, settings_.look_every));
        pause = std::min(pause * 2, settings_.last_retry);
    }

    bool claim() {
        Json describe = Json::object();
        for (const auto& [name, value] : entry_.describe) describe[name] = value;
        describe["executableSha256"] = sha256_;
        // The same bits every time: the ledger gives a runner that lost the answer the same permission again.
        const Json body{{"schemaVersion", 1}, {"contractVersion", kContractVersion}, {"attemptId", order_.attempt_id}, {"ledgerEpoch", order_.ledger_epoch},
                        {"nonce", lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32))}, {"describe", describe}};
        const auto until = ports_.steady_clock() + settings_.claim_within;
        std::optional<milliseconds> counted_from;
        for (auto pause = settings_.first_retry; ports_.steady_clock() < until && !ports_.stopping(); wait(pause)) {
            const auto sent = ports_.steady_clock();
            const auto answer = post(kClaimPath, body, "");
            // The ledger counts the time from the first claim that arrived, also when its answer was lost.
            if (!counted_from && (answer.status != 0 ? answer.status != 503 : answer.maybe_arrived)) counted_from = sent;
            if (answer.status == 200) return take(answer.body, counted_from.value_or(sent));
            if (is_final(answer.status)) {
                ports_.log("the claim was refused: HTTP " + std::to_string(answer.status));
                return false;
            }
        }
        ports_.log("the claim was never answered");
        return false;
    }

    bool take(const std::string& text, milliseconds counted_from) {
        const auto answer = lapilli::json::try_parse(text);
        if (!answer || !flag_of(*answer, "granted")) {
            ports_.log("the ledger did not permit it: " + (answer ? text_of(*answer, "reason") : std::string("unreadable answer")));
            return false;
        }
        key_ = text_of(*answer, "key");
        const auto work = answer->value("work", Json::object());
        const auto kind = text_of(work, "kind");
        const auto length = [&](const char* name) {
            const auto it = work.is_object() ? work.find(name) : work.end();
            return work.is_object() && it != work.end() && it->is_number_integer() ? milliseconds(std::clamp<long long>(it->get<long long>(), 0, kLongest.count())) : milliseconds(0);
        };
        work_ = {kind == "service", length("timeLimitMs"), length("cleanupMs"), work.is_object() ? work.value("input", Json::object()) : Json::object(), step_env(work)};
        const bool same = text_of(work, "service") == order_.service && text_of(work, "operation") == order_.operation && text_of(work, "profile") == order_.profile;
        if (key_.empty() || !same || (kind != "one-shot" && kind != "service") || work_.time_limit.count() == 0) {
            // The permission is spent. Its key lapses by itself; what it was for is not what this runner was told.
            ports_.log("the permitted work is not the ordered one");
            if (!key_.empty()) (void)finish({"failed", "work_mismatch"}, false, std::nullopt, 0);
            return false;
        }
        counted_from_ = counted_from;
        return true;
    }

    Why watch(Product& product) {
        const auto limit = counted_from_ + work_.time_limit;
        auto next_report = ports_.steady_clock();
        auto next_health = next_report;
        for (;;) {
            if (product.poll()) return Why::product_ended;
            if (ports_.stopping()) return Why::runner_stopped;
            const auto now = ports_.steady_clock();
            const bool over = now >= limit;
            if (work_.service && entry_.health && (over || now >= next_health)) {
                health_ = ports_.health(entry_.health->url);
                was_ready_ = was_ready_ || health_->ok;
                next_health = now + entry_.health->every;
            }
            if (over || now >= next_report) {
                next_report = now + settings_.report_every;
                if (const auto stop = report(product); stop && !over) return *stop;
            }
            if (over) return Why::time_limit;
            ports_.sleep(settings_.look_every);
        }
    }

    /** Set when the ledger wants it to end. No answer is no reason to stop: the permission holds until its time is up. */
    std::optional<Why> report(const Product& product) {
        const bool ready = !work_.service || (health_ && health_->ok);
        Json body{{"schemaVersion", 1}, {"attemptId", order_.attempt_id}, {"sequence", ++sequence_}, {"observedAt", iso(ports_.wall_clock())},
                  {"product", Json{{"state", ready ? "ready" : was_ready_ ? "degraded" : "starting"}, {"pid", product.pid()}, {"startedAt", iso(started_at_)}}}};
        if (health_) body["health"] = Json{{"httpStatus", std::clamp(health_->http_status, 0, 599)}, {"ok", health_->ok}};
        const auto answer = post(kReportPath, body, key_);
        if (answer.status == 200) {
            const auto told = lapilli::json::try_parse(answer.body);
            if (told && !flag_of(*told, "accepted") && told->contains("accepted")) {
                ports_.log("the report was refused: " + text_of(*told, "reason"));
                return Why::refused;
            }
            if (told && flag_of(*told, "cancel")) return Why::cancelled;
            return std::nullopt;
        }
        if (is_final(answer.status)) {
            ports_.log("the report was refused: HTTP " + std::to_string(answer.status));
            return Why::refused;
        }
        return std::nullopt;
    }

    void stop(Product& product, Why why) {
        clean_up_until_ = ports_.steady_clock() + std::clamp(work_.clean_up, milliseconds(1000), kLongest);
        if (why == Why::product_ended) return;
        product.ask_to_stop();
        const auto until = ports_.steady_clock() + (clean_up_until_ - ports_.steady_clock()) / kAskShare;
        while (!product.poll() && ports_.steady_clock() < until) ports_.sleep(settings_.look_every);
    }
    [[nodiscard]] milliseconds clean_up_left() const { return std::max(clean_up_until_ - ports_.steady_clock(), milliseconds(500)); }

    /** Says that this step's records are complete. Whatever comes of it, the result of the attempt is the same. */
    void close_records() const {
        if (!entry_.harness_close || work_.step.empty()) return;
        try {
            ProductStart start{.executable = entry_.harness_close->nexus, .args = {"harness", "close", "--store", entry_.harness_close->store}, .cwd = entry_.cwd, .env = product_env(entry_, own_env_), .log_file = {}};
            start.env.insert(start.env.end(), work_.step.begin(), work_.step.end());
            const auto nexus = ports_.start(start);
            const auto until = ports_.steady_clock() + kCloseWithin;
            auto ended = nexus->poll();
            for (; !ended && ports_.steady_clock() < until; ended = nexus->poll()) ports_.sleep(std::min(settings_.look_every, milliseconds(200)));
            (void)nexus->end_all(milliseconds(500));
            if (ended && ended->code == 0) return;
            ports_.log(ended ? "nexus did not close the records of this step" : "nexus did not answer in time; the records of this step are not closed");
        } catch (const std::exception&) {
            ports_.log("nexus could not be started; the records of this step are not closed");
        }
    }

    [[nodiscard]] Ending ending(Why why, const std::optional<ProductExit>& exited) const {
        switch (why) {
            case Why::product_ended:
                // A service that ends before its time has not served.
                if (work_.service) return {"failed", "service_exited"};
                if (exited && exited->code == 0) return {"succeeded", ""};
                return {"failed", exited && exited->code ? "exit_code" : "killed_by_signal"};
            case Why::time_limit:
                return work_.service ? Ending{"succeeded", ""} : Ending{"failed", "time_limit"};
            case Why::cancelled:
                return {"cancelled", "cancel_requested"};
            case Why::refused:
                return {"failed", "report_refused"};
            case Why::runner_stopped:
                return {"failed", "runner_stopped"};
        }
        return {"failed", "unknown_end"};
    }

    RunnerEnd finish(const Ending& ending, bool started, std::optional<long long> exit_code, std::optional<long long> left) {
        const char* cleanup = !left ? "unknown" : *left == 0 ? "clean" : "leftover";
        Json body{{"schemaVersion", 1}, {"attemptId", order_.attempt_id}, {"outcome", ending.outcome}, {"productStarted", started}, {"exitCode", exit_code ? Json(*exit_code) : Json(nullptr)},
                  {"cleanup", Json{{"state", cleanup}, {"remaining", left ? Json(*left) : Json(nullptr)}}}, {"finishedAt", iso(ports_.wall_clock())}};
        if (!ending.reason.empty()) body["reason"] = ending.reason;
        if (auto answer = started ? answer_in(files_dir_) : std::nullopt) body["answer"] = std::move(*answer);
        ports_.log("ended: " + ending.outcome + (ending.reason.empty() ? "" : " (" + ending.reason + ")") + ", clean-up " + cleanup);
        const auto begun = ports_.steady_clock();
        auto pause = settings_.first_retry;
        for (;;) {
            // The same bytes each time, so that the ledger knows a repeat from another result.
            const auto answer = post(kFinishPath, body, key_);
            if (answer.status == 200 || answer.status == 202) {
                const auto told = lapilli::json::try_parse(answer.body);
                const auto status = told ? text_of(*told, "status") : std::string();
                if (status == "kept") {
                    // The worker Cc has it on disk, or GitHub has it on the branch; either way it reaches the ledger without this runner.
                    ports_.log("the result is kept until the ledger takes it");
                    return RunnerEnd::recorded;
                }
                if (status == "accepted" || status == "duplicate") return RunnerEnd::recorded;
                ports_.log("the result was refused: " + (told ? text_of(*told, "reason") : std::string("unreadable answer")));
                return RunnerEnd::not_recorded;
            }
            if (is_final(answer.status)) {
                ports_.log("the result was refused: HTTP " + std::to_string(answer.status));
                return RunnerEnd::not_recorded;
            }
            const bool stopping = ports_.stopping();
            const auto waited = ports_.steady_clock() - begun;
            if (waited >= (stopping ? settings_.finish_when_stopping : settings_.finish_within)) {
                ports_.log("the result was never taken");
                return RunnerEnd::not_recorded;
            }
            if (stopping) ports_.sleep(std::min(pause, milliseconds(1000)));
            else wait(pause);
        }
    }

    const Order& order_;
    const ProductEntry& entry_;
    const std::string& sha256_;
    const std::string& log_file_;
    const lapilli::process::EnvList& own_env_;
    const RunnerPorts& ports_;
    const RunnerSettings& settings_;
    const std::string& files_dir_;
    std::string key_;
    Work work_;
    milliseconds counted_from_{0};
    milliseconds started_at_{0};
    milliseconds clean_up_until_{0};
    std::optional<HealthSeen> health_;
    bool was_ready_ = false;
    long long sequence_ = 0;
};

} // namespace

RunnerEnd run_attempt(const Order& order, const ProductEntry& product, const std::string& executable_sha256, const std::string& log_file, const lapilli::process::EnvList& own_env, const RunnerPorts& ports,
                      const RunnerSettings& settings, const std::string& files_dir) {
    return Attempt(order, product, executable_sha256, log_file, own_env, ports, settings, files_dir).run();
}

bool says_ok(const std::string& body) {
    const auto value = lapilli::json::try_parse(body);
    return value && flag_of(*value, "ok");
}

} // namespace excubitor::session_run
