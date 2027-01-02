// Domain: local-control
#include "common/health_proof.hpp"
#include "common/env.hpp"
#include "supervisor/excubitor_backend.hpp"

#include "process/breakaway.hpp"
#include "process/identity.hpp"
#include "process/lifecycle.hpp"
#include "process/service_spawn.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#endif

namespace excubitor::supervisor {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

ReadinessDecision readiness_decision(long long elapsed_ms, long long timeout_ms, bool process_alive, bool extended) {
    if (!process_alive) return ReadinessDecision::exited;
    const long long deadline = extended ? timeout_ms * 2 : timeout_ms;
    if (elapsed_ms < deadline) return ReadinessDecision::wait;
    return extended ? ReadinessDecision::timeout : ReadinessDecision::extend;
}

namespace {

/** parseBackendReadinessTimeoutMs. */
std::optional<long long> parse_readiness_timeout(const Json& raw) {
    double value = 0;
    if (raw.is_number()) {
        value = raw.get<double>();
    } else if (raw.is_string()) {
        static const std::regex digits("^\\d+$");
        const std::string text = lapilli::text::js_trim(raw.get<std::string>());
        if (!std::regex_match(text, digits) || text.size() > 16) return std::nullopt;
        value = std::stod(text);
    } else {
        return std::nullopt;
    }
    if (!(std::floor(value) == value) || std::fabs(value) > 9007199254740991.0) return std::nullopt;
    const auto whole = static_cast<long long>(value);
    if (whole < kMinBackendReadinessTimeoutMs || whole > kMaxBackendReadinessTimeoutMs) return std::nullopt;
    return whole;
}

std::string invalid_detail(const std::string& raw) {
    return lapilli::json::stringify(Json(lapilli::text::js_slice(raw, 0, 64))) + " is not an integer within " +
           std::to_string(kMinBackendReadinessTimeoutMs) + ".." + std::to_string(kMaxBackendReadinessTimeoutMs) + " ms";
}

std::string js_string(const Json& value) {
    if (value.is_string()) return value.get<std::string>();
    return lapilli::json::stringify(value);
}

} // namespace

ReadinessTimeoutResolution resolve_backend_readiness_timeout(const std::optional<std::string>& env, const Json& configured) {
    ReadinessTimeoutResolution out;
    const std::string env_raw = env ? lapilli::text::js_trim(*env) : std::string();
    if (!env_raw.empty()) {
        if (const auto value = parse_readiness_timeout(Json(env_raw))) {
            out.value = *value;
            out.source = "env";
            return out;
        }
        out.ignored.push_back("env: " + invalid_detail(env_raw));
    }
    if (!configured.is_null()) {
        if (const auto value = parse_readiness_timeout(configured)) {
            out.value = *value;
            out.source = "config";
            return out;
        }
        out.ignored.push_back("config: " + invalid_detail(js_string(configured)));
    }
    return out;
}

namespace {

std::string message_of(const std::exception& error) { return error.what(); }

std::optional<std::string> text_field(const Json& value, const char* key) {
    const auto found = value.find(key);
    if (found == value.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

std::optional<long long> int_field(const Json& value, const char* key) {
    const auto found = value.find(key);
    if (found == value.end() || !found->is_number()) return std::nullopt;
    const double number = found->get<double>();
    if (std::floor(number) != number) return std::nullopt;
    return static_cast<long long>(number);
}

/** positiveInteger. */
std::optional<long long> positive_integer(const std::optional<Json>& health, const char* key) {
    if (!health || !health->is_object()) return std::nullopt;
    const auto value = int_field(*health, key);
    return value && *value > 0 ? value : std::nullopt;
}

std::string random_uuid() {
    std::string hex = lapilli::crypto::random_hex(16);
    hex[12] = '4';
    const char variant[] = "89ab";
    hex[16] = variant[static_cast<unsigned char>(hex[16]) % 4];
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20);
}

} // namespace

struct ExcubitorBackendController::Shared : std::enable_shared_from_this<Shared> {
    struct Child {
        std::uint64_t id = 0;
        long long pid = 0;
        bool exited = false;
    };

    BackendDeps deps;
    /** runLifecycle: one operation at a time. */
    std::mutex lifecycle;
    /** emitStatus: the writes in order. */
    std::mutex status_write;
    mutable std::mutex m;
    std::condition_variable changed;

    std::optional<Child> child;
    std::uint64_t next_child_id = 0;
    std::optional<long long> adopted_pid;
    std::optional<std::string> instance_token;
    std::string state = "stopped";
    std::string desired_state = "stopped";
    long long restart_count = 0;
    std::optional<long long> last_exit_code;
    std::optional<std::string> last_signal;
    std::optional<std::string> last_error;
    std::optional<long long> last_startup_ms;
    std::uint64_t restart_timer = 0;
    std::uint64_t next_timer = 0;
    std::uint64_t monitor_generation = 0;
    std::uint64_t owned_monitor = 0;
    std::uint64_t adopted_monitor = 0;
    int owned_health_failures = 0;
    int adopted_identity_failures = 0;
    std::optional<Clock::time_point> adopted_unready_since;
    bool preserving = false;
    bool closed = false;
    /** Timer and monitor threads still running (the destructor waits for them). */
    int workers = 0;

    // ----- status ------------------------------------------------------------------------------

    Json status_locked() const {
        Json out = Json::object();
        out["kind"] = "excubitor-status";
        out["state"] = state;
        out["desired_state"] = desired_state;
        const std::optional<long long> pid = child ? std::optional<long long>(child->pid) : adopted_pid;
        out["pid"] = pid ? Json(*pid) : Json(nullptr);
        out["restart_count"] = restart_count;
        out["last_exit_code"] = last_exit_code ? Json(*last_exit_code) : Json(nullptr);
        out["last_signal"] = last_signal ? Json(*last_signal) : Json(nullptr);
        out["last_error"] = last_error ? Json(*last_error) : Json(nullptr);
        out["instance_token"] = instance_token ? Json(*instance_token) : Json(nullptr);
        out["last_startup_ms"] = last_startup_ms ? Json(*last_startup_ms) : Json(nullptr);
        return out;
    }

    Json status() const {
        std::lock_guard lock(m);
        return status_locked();
    }

    /** emitStatus: throws what the write threw. */
    void emit_status() {
        std::lock_guard write(status_write);
        const Json snapshot = status();
        if (deps.on_status) deps.on_status(snapshot);
    }

    /** `void emitStatus().catch(onError)`. */
    void emit_status_quietly() {
        try {
            emit_status();
        } catch (const std::exception& error) {
            report(message_of(error));
        }
    }

    void report(const std::string& message) const {
        if (deps.on_error) deps.on_error(message);
    }

    // ----- small helpers -----------------------------------------------------------------------

    bool pid_alive(long long pid) const { return deps.is_alive(pid); }

    HealthProbe probe(const std::string& token) const {
        return deps.private_health && !token.empty() ? deps.private_health(token) : deps.probe_health();
    }

    std::optional<Json> read_health_identity(const std::string& token={}) const {
        const HealthProbe health = probe(token);
        return health.body && health.body->is_object() ? health.body : std::nullopt;
    }

    bool service_ready(const Json& health) const {
        const auto field=deps.profile==BackendProfile::isolated_collection ? "collection_ready" : "native_ready";
        return health.is_object() && health.contains("ok") && health.at("ok")==true &&
               health.contains("service") && health.at("service")=="excubitor" &&
               health.contains(field) && health.at(field)==true;
    }

    std::optional<Json> matching_health(long long pid, const std::string& token) const {
        auto health = read_health_identity(token);
        if (!health || int_field(*health, "pid") != pid || text_field(*health, "instance_token") != token) return std::nullopt;
        return health;
    }

    bool matches_health_identity(long long pid, const std::string& token) const {
        return matching_health(pid, token).has_value();
    }

    long long readiness_timeout_ms() const {
        return deps.readiness_timeout_ms ? deps.readiness_timeout_ms() : kDefaultBackendReadinessTimeoutMs;
    }

    template <typename Operation>
    auto run_lifecycle(Operation&& operation) -> decltype(operation()) {
        std::lock_guard lock(lifecycle);
        return operation();
    }

    /** Runs `body` on a counted thread that the destructor waits for. */
    void spawn_worker(std::function<void(Shared&)> body) {
        {
            std::lock_guard lock(m);
            ++workers;
        }
        std::thread([self = shared_from_this(), body = std::move(body)] {
            try {
                body(*self);
            } catch (const std::exception& error) {
                self->report(message_of(error));
            } catch (...) {
                self->report("unknown error");
            }
            {
                std::lock_guard lock(self->m);
                --self->workers;
            }
            self->changed.notify_all();
        }).detach();
    }

    /** Sleeps until `duration` passed (true) or `still` stops holding / the controller closes (false). */
    bool sleep_while(milliseconds duration, const std::function<bool()>& still) {
        std::unique_lock lock(m);
        const auto deadline = Clock::now() + duration;
        while (true) {
            if (closed || !still()) return false;
            if (changed.wait_until(lock, deadline) == std::cv_status::timeout) return !closed && still();
        }
    }

    // ----- restart timer -----------------------------------------------------------------------

    void cancel_restart_locked() {
        if (restart_timer == 0) return;
        restart_timer = 0;
        changed.notify_all();
    }

    void cancel_restart() {
        std::lock_guard lock(m);
        cancel_restart_locked();
    }

    void schedule_restart() {
        std::uint64_t token = 0;
        milliseconds delay{0};
        {
            std::lock_guard lock(m);
            if (closed || preserving || desired_state != "running" || restart_timer != 0) return;
            const long long base = deps.restart_base_delay.count();
            const long long maximum = deps.restart_max_delay.count();
            const long long exponent = std::max<long long>(0, restart_count - 1);
            const double scaled = static_cast<double>(base) * std::pow(2.0, static_cast<double>(std::min<long long>(exponent, 62)));
            delay = milliseconds(static_cast<long long>(std::min<double>(static_cast<double>(maximum), scaled)));
            token = ++next_timer;
            restart_timer = token;
        }
        spawn_worker([token, delay](Shared& self) {
            if (!self.sleep_while(delay, [&] { return self.restart_timer == token; })) return;
            {
                std::lock_guard lock(self.m);
                if (self.restart_timer != token) return;
                self.restart_timer = 0;
            }
            try {
                self.start();
            } catch (const std::exception& error) {
                self.report(message_of(error));
                self.schedule_restart();
            }
        });
    }

    // ----- monitors ----------------------------------------------------------------------------

    void cancel_owned_monitor_locked() {
        owned_monitor = 0;
        owned_health_failures = 0;
        ++monitor_generation;
        changed.notify_all();
    }

    void cancel_adopted_monitor_locked() {
        adopted_monitor = 0;
        ++monitor_generation;
        changed.notify_all();
    }

    void clear_adopted_locked() {
        cancel_adopted_monitor_locked();
        adopted_pid.reset();
        instance_token.reset();
        adopted_identity_failures = 0;
    }

    void start_adopted_monitor() {
        std::uint64_t generation = 0;
        {
            std::lock_guard lock(m);
            cancel_adopted_monitor_locked();
            adopted_identity_failures = 0;
            adopted_unready_since.reset();
            generation = ++monitor_generation;
            adopted_monitor = generation;
        }
        const auto grace = milliseconds(readiness_timeout_ms());
        spawn_worker([generation, grace](Shared& self) {
            while (self.sleep_while(self.deps.adopted_monitor_interval, [&] { return self.adopted_monitor == generation; })) {
                try {
                    self.check_adopted_identity(generation, grace);
                } catch (const std::exception& error) {
                    self.report(message_of(error));
                }
            }
        });
    }

    void start_owned_monitor(std::uint64_t child_id, long long pid, const std::string& token) {
        std::uint64_t generation = 0;
        {
            std::lock_guard lock(m);
            cancel_owned_monitor_locked();
            generation = ++monitor_generation;
            owned_monitor = generation;
        }
        spawn_worker([generation, child_id, pid, token](Shared& self) {
            while (self.sleep_while(self.deps.health_monitor_interval, [&] { return self.owned_monitor == generation; })) {
                try {
                    self.check_owned_health(child_id, pid, token, generation);
                } catch (const std::exception& error) {
                    self.report(message_of(error));
                }
            }
        });
    }

    bool owned_still(std::uint64_t child_id, const std::string& token, std::uint64_t generation) const {
        return !preserving && generation == monitor_generation && child && child->id == child_id && instance_token == token &&
               state == "running";
    }

    void check_owned_health(std::uint64_t child_id, long long pid, const std::string& token, std::uint64_t generation) {
        {
            std::lock_guard lock(m);
            if (!owned_still(child_id, token, generation)) return;
        }
        const auto health = matching_health(pid, token);
        const bool matches = health && service_ready(*health);
        int failures = 0;
        {
            std::lock_guard lock(m);
            if (!owned_still(child_id, token, generation)) return;
            if (matches) {
                owned_health_failures = 0;
                return;
            }
            ++owned_health_failures;
            if (owned_health_failures < deps.health_failure_threshold) return;
            failures = owned_health_failures;
            owned_monitor = 0; // clearInterval: this loop ends; the generation stays
            changed.notify_all();
        }
        run_lifecycle([&] {
            std::optional<Child> target;
            const std::string message = std::string(health ? "Excubitor relay not ready " : "Excubitor backend health identity failed ") + std::to_string(failures) + " consecutive checks";
            {
                std::lock_guard lock(m);
                if (preserving || generation != monitor_generation) return;
                if (!child || child->id != child_id || instance_token != token || desired_state != "running") return;
                target = child;
                state = "crashed";
                last_error = message;
            }
            // Say why and which pid before killing it: a restart clears last_error.
            report(message + "; terminating pid=" + std::to_string(pid));
            emit_status();
            try {
                terminate_child(*target);
            } catch (const std::exception& error) {
                {
                    std::lock_guard lock(m);
                    last_error = message + "; cleanup failed: " + message_of(error);
                    ++restart_count;
                }
                emit_status();
                schedule_restart();
            }
        });
    }

    void check_adopted_identity(std::uint64_t generation, milliseconds grace) {
        long long pid = 0;
        std::string token;
        {
            std::lock_guard lock(m);
            if (preserving || generation != monitor_generation) return;
            if (!adopted_pid || !instance_token) return;
            pid = *adopted_pid;
            token = *instance_token;
        }
        const bool alive = pid_alive(pid);
        const auto health = alive ? matching_health(pid, token) : std::nullopt;
        const bool matches = health.has_value();
        const bool unready = matches && !service_ready(*health);
        bool stop_now = false;
        {
            std::lock_guard lock(m);
            if (preserving || generation != monitor_generation) return;
            if (adopted_pid != pid || instance_token != token) return;
            if (matches) {
                adopted_identity_failures = 0;
                stop_now = desired_state == "stopped";
                if (!unready) adopted_unready_since.reset();
            } else {
                adopted_unready_since.reset();
            }
        }
        if (matches) {
            if (stop_now) {
                run_lifecycle([&] {
                    {
                        std::lock_guard lock(m);
                        if (preserving || generation != monitor_generation) return;
                        if (adopted_pid != pid || instance_token != token || desired_state != "stopped") return;
                        state = "stopping";
                    }
                    emit_status();
                    try {
                        deps.terminate_adopted(pid);
                        {
                            std::lock_guard lock(m);
                            clear_adopted_locked();
                            state = "stopped";
                            last_error.reset();
                        }
                        emit_status();
                    } catch (const std::exception& error) {
                        {
                            std::lock_guard lock(m);
                            state = "crashed";
                            last_error = message_of(error);
                        }
                        emit_status();
                    }
                });
                return;
            }
            if (unready) {
                bool expired = false;
                bool notify = false;
                {
                    std::lock_guard lock(m);
                    if (preserving || generation != monitor_generation || desired_state != "running") return;
                    if (!adopted_unready_since) adopted_unready_since = Clock::now();
                    notify = state != "starting";
                    state = "starting";
                    expired = Clock::now() - *adopted_unready_since >= grace;
                }
                if (notify) emit_status();
                if (expired) run_lifecycle([&] {
                    // Recheck identity and readiness after waiting for the lifecycle lock.
                    const auto latest = matching_health(pid, token);
                    if (!latest || service_ready(*latest)) return;
                    {
                        std::lock_guard lock(m);
                        if (preserving || generation != monitor_generation || desired_state != "running") return;
                    }
                    deps.terminate_adopted(pid);
                    // Keep tracking the pid. The dead-process path schedules a single restart.
                });
                return;
            }
            bool changed_state = false;
            {
                std::lock_guard lock(m);
                if (state != "running" && desired_state == "running") {
                    state = "running";
                    last_error.reset();
                    changed_state = true;
                }
            }
            if (changed_state) emit_status();
            return;
        }
        if (alive) {
            {
                std::lock_guard lock(m);
                ++adopted_identity_failures;
                if (adopted_identity_failures < deps.adopted_identity_failure_threshold) return;
                state = "crashed";
                last_error = "adopted Excubitor pid=" + std::to_string(pid) + " is alive but health identity failed " +
                             std::to_string(adopted_identity_failures) + " consecutive checks; refusing replacement";
            }
            emit_status();
            return;
        }
        bool restart = false;
        {
            std::lock_guard lock(m);
            clear_adopted_locked();
            if (desired_state == "running") {
                state = "crashed";
                ++restart_count;
                restart = true;
            } else {
                state = "stopped";
                last_error.reset();
            }
        }
        emit_status();
        if (restart) schedule_restart();
    }

    // ----- the spawned child -------------------------------------------------------------------

    void watch_child(std::uint64_t id, long long pid) {
        std::thread([self = shared_from_this(), id, pid] {
            BackendExit exit;
            try {
                exit = self->deps.wait_exit(pid);
            } catch (...) {
            }
            self->handle_exit(id, exit);
        }).detach();
    }

    /** handleExit (on the watcher thread). */
    void handle_exit(std::uint64_t id, const BackendExit& exit) {
        bool restart = false;
        {
            std::lock_guard lock(m);
            if (!child || child->id != id) return;
            child->exited = true;
            if (closed) {
                child.reset();
                changed.notify_all();
                return;
            }
            cancel_owned_monitor_locked();
            child.reset();
            instance_token.reset();
            last_exit_code = exit.code;
            last_signal = exit.signal;
            if (desired_state == "running") {
                state = "crashed";
                ++restart_count;
            } else {
                state = "stopped";
            }
            restart = true;
            changed.notify_all();
        }
        emit_status_quietly();
        if (restart) schedule_restart();
    }

    bool child_gone(std::uint64_t id) const { return !child || child->id != id || child->exited; }

    /** Waits for the child to exit; false at the deadline. */
    bool wait_child_exit(std::uint64_t id, milliseconds timeout) {
        std::unique_lock lock(m);
        return changed.wait_for(lock, timeout, [&] { return child_gone(id); });
    }

    /** terminateChild: SIGTERM, then SIGKILL after the stop timeout. */
    void terminate_child(const Child& target) {
        {
            std::lock_guard lock(m);
            if (child_gone(target.id)) return;
        }
        if (!deps.signal(target.pid, false)) {
            std::lock_guard lock(m);
            if (!child_gone(target.id)) throw std::runtime_error("failed to signal Excubitor backend pid=" + std::to_string(target.pid));
        }
        if (wait_child_exit(target.id, deps.stop_timeout)) return;
        if (!deps.signal(target.pid, true)) {
            std::lock_guard lock(m);
            if (!child_gone(target.id)) {
                throw std::runtime_error("failed to force-stop Excubitor backend pid=" + std::to_string(target.pid));
            }
        }
        if (!wait_child_exit(target.id, deps.force_stop_timeout)) {
            throw std::runtime_error("Excubitor backend did not exit within " + std::to_string(deps.force_stop_timeout.count()) + "ms");
        }
    }

    /** waitForHealth: /health must name this pid and token. */
    void wait_for_health(std::uint64_t id, long long pid, const std::string& token) {
        const long long timeout = readiness_timeout_ms();
        const auto started = Clock::now();
        bool extended = false;
        std::string last = "health endpoint did not respond";
        while (true) {
            bool alive = false;
            {
                std::lock_guard lock(m);
                alive = !child_gone(id);
            }
            const long long elapsed = std::chrono::duration_cast<milliseconds>(Clock::now() - started).count();
            switch (readiness_decision(elapsed, timeout, alive, extended)) {
            case ReadinessDecision::exited:
                throw std::runtime_error("Excubitor backend exited before health readiness (" + last + ")");
            case ReadinessDecision::timeout:
                throw std::runtime_error("Excubitor backend health readiness timed out after " + std::to_string(timeout * 2) + "ms (" +
                                         std::to_string(timeout) + "ms extended once while the process was alive): " + last);
            case ReadinessDecision::extend:
                extended = true;
                if (deps.on_readiness) {
                    BackendReadinessEvent event;
                    event.kind = "extended";
                    event.pid = pid;
                    event.timeout_ms = timeout;
                    event.last_error = last;
                    deps.on_readiness(event);
                }
                break;
            case ReadinessDecision::wait:
                break;
            }
            const HealthProbe health = probe(token);
            if (health.body) {
                const bool same = health.body->is_object() && int_field(*health.body, "pid") == std::optional<long long>(pid) &&
                                  text_field(*health.body, "instance_token") == token;
                if (same && service_ready(*health.body)) return;
                last = !same ? "health identity did not match the spawned backend" :
                       deps.profile==BackendProfile::isolated_collection ? "isolated collection not ready" : "native service listing not ready";
            } else {
                last = health.error;
            }
            std::this_thread::sleep_for(deps.readiness_poll);
        }
    }

    std::optional<long long> wait_for_persisted_identity(std::optional<long long> expected_pid, const std::string& token, bool* ready = nullptr) {
        const auto deadline = Clock::now() + milliseconds(readiness_timeout_ms());
        while (true) {
            const auto health = read_health_identity(token);
            const auto health_pid = positive_integer(health, "pid");
            if (health_pid && text_field(*health, "instance_token") == token && (!expected_pid || *health_pid == *expected_pid) &&
                pid_alive(*health_pid)) {
                if (ready) *ready = service_ready(*health);
                return health_pid;
            }
            if (expected_pid && !pid_alive(*expected_pid)) return std::nullopt;
            const auto now = Clock::now();
            if (now >= deadline) return std::nullopt;
            const auto left = std::chrono::duration_cast<milliseconds>(deadline - now);
            std::this_thread::sleep_for(std::max(milliseconds(1), std::min(deps.readiness_poll, left)));
        }
    }

    // ----- lifecycle operations (under `lifecycle`) --------------------------------------------

    void accept_adopted_identity(long long pid, const std::string& token, const Json& previous, bool ready) {
        {
            std::lock_guard lock(m);
            child.reset();
            adopted_pid = pid;
            instance_token = token;
            desired_state = "running";
            state = ready ? "running" : "starting";
            restart_count = int_field(previous, "restart_count").value_or(0);
            // The persisted startup time describes this pid only if it had already become ready.
            last_startup_ms = text_field(previous, "state") == std::optional<std::string>("running")
                                  ? int_field(previous, "last_startup_ms")
                                  : std::nullopt;
            last_error.reset();
        }
        emit_status();
        start_adopted_monitor();
    }

    bool adopt_internal(const std::optional<Json>& previous) {
        if (!previous) return false;
        const auto pid = int_field(*previous, "pid");
        const auto token = text_field(*previous, "instance_token");
        if (!pid || *pid == 0 || !token || token->empty() || !pid_alive(*pid)) return false;
        const auto health = matching_health(*pid, *token);
        if (!health) return false;
        accept_adopted_identity(*pid, *token, *previous, service_ready(*health));
        return true;
    }

    bool recover_persisted_running(const Json& previous) {
        const auto token = text_field(previous, "instance_token");
        if (!token || token->empty()) return false;
        const auto expected = int_field(previous, "pid");
        const bool candidate_alive = expected && pid_alive(*expected);
        const bool reserved = text_field(previous, "state") == std::optional<std::string>("starting") && !expected;
        if (!candidate_alive && !reserved) return false;

        // The launch reservation (token) is persisted before the spawn and the pid right after it:
        // wait for that token at /health instead of racing a second backend into the same port.
        bool ready = false;
        const auto recovered = wait_for_persisted_identity(expected, *token, &ready);
        if (recovered) {
            accept_adopted_identity(*recovered, *token, previous, ready);
            return true;
        }
        if (expected && pid_alive(*expected)) {
            std::string message;
            {
                std::lock_guard lock(m);
                adopted_pid = expected;
                instance_token = token;
                desired_state = "running";
                state = "crashed";
                restart_count = int_field(previous, "restart_count").value_or(0);
                message = "persisted Excubitor pid=" + std::to_string(*expected) +
                          " is alive but health identity could not be verified; refusing replacement";
                last_error = message;
            }
            emit_status();
            start_adopted_monitor();
            throw std::runtime_error(message);
        }
        std::lock_guard lock(m);
        instance_token.reset();
        return false;
    }

    Json recover_stopped(const Json& previous) {
        {
            std::lock_guard lock(m);
            desired_state = "stopped";
            cancel_restart_locked();
            cancel_owned_monitor_locked();
            clear_adopted_locked();
            restart_count = int_field(previous, "restart_count").value_or(0);
            last_exit_code = int_field(previous, "last_exit_code");
            last_signal = text_field(previous, "last_signal");
            last_error = text_field(previous, "last_error");
            last_startup_ms = int_field(previous, "last_startup_ms");
        }
        const auto pid = int_field(previous, "pid");
        const auto token = text_field(previous, "instance_token");
        if (pid && *pid != 0 && token && !token->empty() && pid_alive(*pid)) {
            const auto recovered = wait_for_persisted_identity(*pid, *token);
            if (!recovered && pid_alive(*pid)) {
                std::string message;
                {
                    std::lock_guard lock(m);
                    adopted_pid = pid;
                    instance_token = token;
                    state = "crashed";
                    message = "stopped Excubitor pid=" + std::to_string(*pid) +
                              " is alive but health identity could not be verified; refusing to discard it";
                    last_error = message;
                }
                emit_status();
                start_adopted_monitor();
                throw std::runtime_error(message);
            }
            if (recovered) {
                {
                    std::lock_guard lock(m);
                    adopted_pid = recovered;
                    instance_token = token;
                    state = "stopping";
                }
                // Persist the stopped intent before terminating, so a crash here cannot restart it.
                emit_status();
                try {
                    deps.terminate_adopted(*recovered);
                } catch (const std::exception& error) {
                    {
                        std::lock_guard lock(m);
                        state = "crashed";
                        last_error = message_of(error);
                    }
                    emit_status();
                    throw;
                }
                std::lock_guard lock(m);
                clear_adopted_locked();
            }
        }
        {
            std::lock_guard lock(m);
            state = "stopped";
            instance_token.reset();
        }
        emit_status();
        return status();
    }

    Json start_internal() {
        std::optional<long long> adopted;
        std::optional<Child> current;
        std::string current_state;
        {
            std::lock_guard lock(m);
            desired_state = "running";
            cancel_restart_locked();
            adopted = adopted_pid;
            current = child;
            current_state = state;
        }
        if (adopted) {
            if (pid_alive(*adopted)) {
                std::optional<std::string> token;
                {
                    std::lock_guard lock(m);
                    token = instance_token;
                }
                if (auto health = token ? matching_health(*adopted, *token) : std::nullopt) {
                    {
                        std::lock_guard lock(m);
                        state = service_ready(*health) ? "running" : "starting";
                        last_error.reset();
                    }
                    emit_status();
                    start_adopted_monitor();
                    return status();
                }
                throw std::runtime_error("refusing to replace unverified live Excubitor pid=" + std::to_string(*adopted));
            }
            std::lock_guard lock(m);
            clear_adopted_locked();
        }
        if (current) {
            if (current_state == "running" || current_state == "starting") return status();
            terminate_child(*current);
            std::lock_guard lock(m);
            if (child) throw std::runtime_error("previous Excubitor backend could not be terminated");
        }
        if (deps.spawn_checks_occupant) {
            if (const auto occupant = read_health_identity()) {
                std::string message;
                {
                    std::lock_guard lock(m);
                    const auto found = occupant->find("pid");
                    const std::string who = found == occupant->end() || found->is_null() ? "unknown" : js_string(*found);
                    state = "crashed";
                    message = "Excubitor port is already served by unowned pid=" + who;
                    last_error = message;
                }
                emit_status();
                throw std::runtime_error(message);
            }
        }

        const std::string token = deps.new_token ? deps.new_token() : random_uuid();
        {
            std::lock_guard lock(m);
            state = "starting";
            instance_token = token;
        }
        try {
            // Persist the token before the spawn: recovery can wait for this exact token.
            emit_status();
        } catch (const std::exception& error) {
            {
                std::lock_guard lock(m);
                state = "crashed";
                ++restart_count;
                last_error = "failed to persist Excubitor launch reservation: " + message_of(error);
                instance_token.reset();
            }
            report(message_of(error));
            schedule_restart();
            throw;
        }
        const auto spawned_at = Clock::now();
        long long pid = 0;
        try {
            pid = deps.spawn(token);
        } catch (const std::exception& error) {
            {
                std::lock_guard lock(m);
                state = "crashed";
                ++restart_count;
                last_error = message_of(error);
                instance_token.reset();
            }
            emit_status_quietly();
            report(message_of(error));
            schedule_restart();
            throw;
        }
        Child spawned;
        {
            std::lock_guard lock(m);
            spawned.id = ++next_child_id;
            spawned.pid = pid;
            child = spawned;
        }
        watch_child(spawned.id, pid);

        try {
            // The backend can outlive the supervisor: publish its identity before readiness work.
            emit_status();
            if (deps.wait_until_ready) {
                deps.wait_until_ready(pid);
            } else {
                wait_for_health(spawned.id, pid, token);
            }
            long long startup = 0;
            {
                std::lock_guard lock(m);
                if (!child || child->id != spawned.id) throw std::runtime_error("Excubitor backend exited before becoming ready");
                startup = std::max<long long>(0, std::chrono::duration_cast<milliseconds>(Clock::now() - spawned_at).count());
                state = "running";
                restart_count = 0;
                last_error.reset();
                last_startup_ms = startup;
            }
            if (deps.on_readiness) {
                BackendReadinessEvent event;
                event.kind = "ready";
                event.pid = pid;
                event.startup_ms = startup;
                deps.on_readiness(event);
            }
            start_owned_monitor(spawned.id, pid, token);
            emit_status();
            return status();
        } catch (const std::exception& error) {
            const std::string readiness_error = message_of(error);
            bool still_current = false;
            {
                std::lock_guard lock(m);
                last_error = readiness_error;
                still_current = child && child->id == spawned.id;
            }
            report(readiness_error);
            if (still_current) {
                try {
                    terminate_child(spawned);
                } catch (const std::exception& termination) {
                    {
                        std::lock_guard lock(m);
                        state = "crashed";
                        last_error = readiness_error + "; cleanup failed: " + message_of(termination);
                    }
                    emit_status_quietly();
                    schedule_restart();
                }
            }
            throw std::runtime_error(readiness_error);
        }
    }

    Json stop_internal() {
        std::optional<long long> adopted;
        std::optional<std::string> token;
        std::optional<Child> current;
        {
            std::lock_guard lock(m);
            desired_state = "stopped";
            cancel_restart_locked();
            cancel_owned_monitor_locked();
            adopted = adopted_pid;
            token = instance_token;
            current = child;
            if (adopted) state = "stopping";
        }
        if (adopted) {
            emit_status();
            try {
                if (!token || !matches_health_identity(*adopted, *token)) {
                    throw std::runtime_error("refusing to stop unverified adopted Excubitor pid=" + std::to_string(*adopted));
                }
                deps.terminate_adopted(*adopted);
                {
                    std::lock_guard lock(m);
                    clear_adopted_locked();
                    state = "stopped";
                }
                emit_status();
                return status();
            } catch (const std::exception& error) {
                {
                    std::lock_guard lock(m);
                    state = "crashed";
                    last_error = message_of(error);
                }
                emit_status();
                throw;
            }
        }
        if (!current) {
            {
                std::lock_guard lock(m);
                state = "stopped";
            }
            emit_status();
            return status();
        }
        {
            std::lock_guard lock(m);
            state = "stopping";
        }
        emit_status();
        try {
            terminate_child(*current);
        } catch (const std::exception& error) {
            {
                std::lock_guard lock(m);
                state = "crashed";
                last_error = message_of(error);
            }
            emit_status();
            throw;
        }
        {
            std::lock_guard lock(m);
            if (child && child->id == current->id) child.reset();
            state = "stopped";
        }
        emit_status();
        return status();
    }

    Json start() {
        {
            std::lock_guard lock(m);
            preserving = false;
        }
        return run_lifecycle([&] { return start_internal(); });
    }
};

// ----- default effects ---------------------------------------------------------------------------

namespace {

#ifdef _WIN32
BackendExit wait_windows_process(long long pid) {
    BackendExit exit;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return exit;
    WaitForSingleObject(process, INFINITE);
    DWORD code = 0;
    if (GetExitCodeProcess(process, &code)) exit.code = static_cast<long long>(code);
    CloseHandle(process);
    return exit;
}
#endif

/** terminatePid: taskkill /T /F (Windows) or SIGTERM then SIGKILL, then wait for the pid to end. */
void terminate_pid(long long pid) {
    const auto wait_gone = [pid](milliseconds timeout) {
        const auto deadline = Clock::now() + timeout;
        while (process::is_pid_alive(pid)) {
            if (Clock::now() >= deadline) return false;
            std::this_thread::sleep_for(milliseconds(50));
        }
        return true;
    };
    if (!process::is_pid_alive(pid)) return;
#ifdef _WIN32
    lapilli::process::Spec spec;
    spec.argv = {"taskkill", "/PID", std::to_string(pid), "/T", "/F"};
    spec.timeout = milliseconds(10000);
    const auto result = lapilli::process::run(spec);
    if (!result.ok() && process::is_pid_alive(pid)) {
        const std::string detail = lapilli::text::sanitize_utf8(result.err);
        throw std::runtime_error("taskkill failed for adopted Excubitor pid=" + std::to_string(pid) + ": " +
                                 (detail.empty() ? std::to_string(result.exit_code) : detail));
    }
#else
    ::kill(static_cast<pid_t>(pid), SIGTERM);
    if (!wait_gone(milliseconds(10000))) ::kill(static_cast<pid_t>(pid), SIGKILL);
#endif
    if (!wait_gone(milliseconds(5000))) throw std::runtime_error("adopted Excubitor pid=" + std::to_string(pid) + " did not terminate");
}

} // namespace

std::string select_native_backend(const std::string& supervisor_executable,
                                  const std::function<bool(const std::string&)>& is_file) {
#ifdef _WIN32
    const char* name = "excubitor-backend.exe";
    const auto slash = supervisor_executable.find_last_of("/\\");
#else
    const char* name = "excubitor-backend";
    const auto slash = supervisor_executable.find_last_of('/');
#endif
    // The same directory, written with the separator the supervisor's own path uses.
    const std::string candidate = slash == std::string::npos ? std::string() : supervisor_executable.substr(0, slash + 1) + name;
    const bool present = !candidate.empty() && is_file(candidate);
    if (!present) throw std::invalid_argument("native backend executable missing");
    return candidate;
}

BackendDeps default_backend_deps(const BackendLaunchConfig& config, BackendProfile profile) {
    const bool isolated = profile == BackendProfile::isolated_collection;
    if (config.port<1 || config.port>65535) throw std::invalid_argument("invalid backend port");
    if (isolated && (config.native_backend_path.empty() ||
#ifdef EXCUBITOR_OWNER_DENY_PORT
                     config.port==EXCUBITOR_OWNER_DENY_PORT
#else
                     true
#endif
                     )) throw std::invalid_argument("isolated collection requires a separate test port");
    BackendDeps deps;
    deps.spawn_checks_occupant = true;
    deps.profile = profile;
    deps.spawn = [config,isolated](const std::string& token) {
        process::SpawnRequest request;
        if (isolated) {
            request.command = config.native_backend_path;
            request.args = {"--fixture-supervised"};
            request.env = {{"PATH",""},{"EXCUBITOR_PORT",std::to_string(config.port)},
                           {"EXCUBITOR_LIFECYCLE_OWNER","fixture-supervisor"},
                           {"EXCUBITOR_SERVICE_MODE","0"}};
        } else {
            if (config.native_backend_path.empty()) throw std::invalid_argument("native backend executable missing");
            request.command = config.native_backend_path;
            request.args = {"--service"};
        }
        request.cwd = config.root_dir;
        if (!isolated) {
            request.env = process::current_environment();
            process::set_env(request.env,"EXCUBITOR_PORT",std::to_string(config.port));
            process::set_env(request.env, "EXCUBITOR_SERVICE_MODE", "1");
            process::set_env(request.env, "EXCUBITOR_SAFE_MODE", "0");
            process::set_env(request.env, "EXCUBITOR_LIFECYCLE_OWNER", "supervisor");
        }
        process::set_env(request.env, "EXCUBITOR_INSTANCE_TOKEN", token);
        request.stdout_path = config.stdout_path;
        request.stderr_path = config.stderr_path;
#ifdef _WIN32
        // Outside the Scheduled Task's job, so the backend outlives a supervisor restart.
        return process::spawn_outside_job(request);
#else
        return process::spawn_service_process(request);
#endif
    };
    deps.wait_exit = [](long long pid) {
#ifdef _WIN32
        return wait_windows_process(pid);
#else
        BackendExit exit;
        int status = 0;
        while (waitpid(static_cast<pid_t>(pid), &status, 0) < 0) {
            if (errno != EINTR) return exit;
        }
        if (WIFEXITED(status)) exit.code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) exit.signal = lapilli::process::signal_name(WTERMSIG(status));
        return exit;
#endif
    };
    deps.signal = [](long long pid, bool force) {
#ifdef _WIN32
        (void)force;
        HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
        if (process == nullptr) return false;
        const bool ok = TerminateProcess(process, 1) != 0;
        CloseHandle(process);
        return ok;
#else
        return ::kill(static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM) == 0;
#endif
    };
    deps.is_alive = [](long long pid) { return process::is_pid_alive(pid); };
    const int port = config.port;
#ifdef __linux__
    if (!isolated && env::get("EXCUBITOR_RESTRICTED")=="1") {
        deps.private_health=[port](const std::string& key)->HealthProbe {
            try {
                auto challenge=health_proof::challenge(key);
                auto reply=loopback_request(port,"GET","/health",{{"Authorization","Bearer "+challenge}},milliseconds(1000));
                if (reply && reply->ok()) {
                    auto body=lapilli::json::parse(reply->body);
                    auto proof=body.at("proof").get<std::string>();
                    body.erase("proof");
                    if (lapilli::crypto::constant_time_equal(proof,health_proof::response(key,challenge,body.dump()))) {
                        body["instance_token"]=key;
                        return {body,{}};
                    }
                }
            } catch (...) {}
            return {std::nullopt,"private health unavailable"};
        };
    }
#endif
    deps.probe_health = [port] {
        HealthProbe probe;
        LoopbackFailure failure;
        const auto response = loopback_get(port, "/health", milliseconds(1000), &failure);
        if (!response) {
            // fetch's own words: an abort at the deadline, else "fetch failed".
            probe.error = failure.message == "The operation was aborted due to timeout" ? failure.message : "fetch failed";
            return probe;
        }
        if (!response->ok()) {
            probe.error = "health returned HTTP " + std::to_string(response->status);
            return probe;
        }
        std::string why;
        probe.body = lapilli::json::try_parse(response->body, {}, &why);
        if (!probe.body) probe.error = why.empty() ? "invalid health JSON" : why;
        return probe;
    };
    deps.terminate_adopted = terminate_pid;
    return deps;
}

// ----- the controller ----------------------------------------------------------------------------

ExcubitorBackendController::ExcubitorBackendController(BackendDeps deps) : shared_(std::make_shared<Shared>()) {
    shared_->deps = std::move(deps);
    if (!shared_->deps.is_alive) shared_->deps.is_alive = [](long long pid) { return process::is_pid_alive(pid); };
    if (!shared_->deps.terminate_adopted) shared_->deps.terminate_adopted = terminate_pid;
    if (!shared_->deps.wait_exit) shared_->deps.wait_exit = [](long long) { return BackendExit{}; };
}

ExcubitorBackendController::~ExcubitorBackendController() {
    std::unique_lock lock(shared_->m);
    shared_->closed = true;
    shared_->changed.notify_all();
    shared_->changed.wait(lock, [this] { return shared_->workers == 0; });
}

Json ExcubitorBackendController::status() const { return shared_->status(); }

bool ExcubitorBackendController::adopt(const std::optional<Json>& previous) {
    return shared_->run_lifecycle([&] { return shared_->adopt_internal(previous); });
}

Json ExcubitorBackendController::recover(const std::optional<Json>& previous) {
    {
        std::lock_guard lock(shared_->m);
        shared_->preserving = false;
    }
    return shared_->run_lifecycle([&] {
        if (previous && text_field(*previous, "desired_state") == std::optional<std::string>("stopped")) {
            return shared_->recover_stopped(*previous);
        }
        if (shared_->adopt_internal(previous)) return shared_->status();
        if (previous && shared_->recover_persisted_running(*previous)) return shared_->status();
        return shared_->start_internal();
    });
}

Json ExcubitorBackendController::start() { return shared_->start(); }

Json ExcubitorBackendController::stop() {
    return shared_->run_lifecycle([&] { return shared_->stop_internal(); });
}

Json ExcubitorBackendController::restart() {
    return shared_->run_lifecycle([&] {
        {
            std::lock_guard lock(shared_->m);
            shared_->state = "restarting";
        }
        shared_->emit_status();
        shared_->stop_internal();
        return shared_->start_internal();
    });
}

void ExcubitorBackendController::preserve_for_supervisor_shutdown() {
    {
        // Invalidate the monitors at once: a probe already in flight must not act afterwards.
        std::lock_guard lock(shared_->m);
        shared_->preserving = true;
        ++shared_->monitor_generation;
    }
    shared_->run_lifecycle([&] {
        {
            std::lock_guard lock(shared_->m);
            shared_->cancel_restart_locked();
            shared_->cancel_owned_monitor_locked();
            shared_->cancel_adopted_monitor_locked();
        }
        shared_->emit_status();
    });
}

} // namespace excubitor::supervisor
