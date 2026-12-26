// Domain: federation
// @spec federation-mesh — 
#include "operations/self_recovery.hpp"

#include "backend/catalog_state.hpp"
#include "common/json_fields.hpp"

#include <algorithm>
#include <stdexcept>
#include <thread>

namespace excubitor::operations {
namespace {

using std::runtime_error;
using supervisor::SupervisorGeneration;

constexpr const char* kActor = "excubitor-self-recovery";
constexpr const char* kViewer = "excubitor-viewer-dmz";

struct Progress {
    SupervisorGeneration old;
    /** supervisor-issued, supervisor-verified, viewer-issued or viewer-verified */
    std::string phase;

    [[nodiscard]] Json json() const { return Json{{"old", Json{{"pid", old.pid}, {"started_at", old.started_at}}}, {"phase", phase}}; }
};

Progress progress_of(const Json& value) {
    static const std::vector<std::string> kPhases{"supervisor-issued", "supervisor-verified", "viewer-issued", "viewer-verified"};
    const Json* old = fields::member(value, "old");
    const auto pid = old == nullptr ? std::nullopt : fields::number(*old, "pid");
    const auto started_at = old == nullptr ? std::nullopt : fields::text(*old, "started_at");
    const std::string phase = fields::text_or_empty(value, "phase");
    if (!pid || *pid <= 0 || !started_at || std::find(kPhases.begin(), kPhases.end(), phase) == kPhases.end()) {
        throw runtime_error("the recovery record of this update cannot be read");
    }
    return {{static_cast<long long>(*pid), *started_at}, phase};
}

class Recovery {
public:
    Recovery(Record& operation, const std::atomic<bool>& stopping, const RecoveryDeps& deps, update::Progress& units)
        : operation_(operation), stopping_(stopping), deps_(deps), units_(units) {}

    void run(const std::string& expected) {
        const auto catalog = deps_.catalog();
        const Json* own = backend::find_service(*catalog, kSelfService);
        root_ = own == nullptr ? deps_.root : fields::text(*own, "cwd").value_or(deps_.root);
        const Json* before = fields::member(operation_.meta, "service_recovery");
        const auto known = before == nullptr ? std::nullopt : std::optional(progress_of(*before));
        const bool at_viewer = known && known->phase.starts_with("viewer");
        units_.enter(at_viewer ? "refresh-viewer" : "restart-supervisor");
        const Progress progress = known ? *known : restart_supervisor();
        wait_for([&] {
            const auto version = deps_.version(root_);
            const auto current = deps_.generation(root_);
            return version && version->generation == current && current != progress.old && version->hash == expected && backend_ready();
        });
        if (progress.phase == "viewer-issued") throw runtime_error("ExView restart result is unknown; inspect service state before retrying");
        if (progress.phase == "viewer-verified") return;
        save({progress.old, "supervisor-verified"});
        step({"supervisor", true, "New supervisor process is ready at " + expected});
        units_.enter("refresh-viewer");
        if (backend::find_service(*catalog, kViewer) != nullptr) refresh_viewer(progress.old);
        save({progress.old, "viewer-verified"});
    }

private:
    void save(const Progress& progress) {
        operation_.meta["service_recovery"] = progress.json();
        deps_.store->set_meta(operation_.id, operation_.meta);
    }
    void step(const StepResult& result) { deps_.store->append_step(operation_.id, result); }

    Progress restart_supervisor() {
        // The old supervisor first ends its own part of the backend's restart.
        wait_for([this] { return backend_ready(); });
        const auto old = deps_.generation(root_);
        const RestartCommand command = deps_.plan(old);
        if (deps_.generation(root_) != old) throw runtime_error("Supervisor changed during restart preparation");
        if (stopping_) throw runtime_error("Self update interrupted before OS restart");
        const Progress issued{old, "supervisor-issued"};
        save(issued);
        deps_.restart(command);
        step({"supervisor_restart", true, "OS service restart accepted"});
        return issued;
    }

    void refresh_viewer(const SupervisorGeneration& old) {
        if (stopping_) throw runtime_error("Self update interrupted before ExView refresh");
        save({old, "viewer-issued"});
        const StepResult result = viewer_step();
        step(result);
        if (!result.ok) throw runtime_error(result.detail);
    }

    StepResult viewer_step() const {
        const auto status = local_control::payload_of(ask(local_control::Target::service(kViewer), std::chrono::seconds(5)), "service-status");
        const auto running = status ? fields::boolean(*status, "running") : std::nullopt;
        if (!running) return {"viewer", false, "ExView の起動状態を確認できません"};
        if (!*running) return {"viewer", true, "ExView は停止中のため起動しません"};
        const bool ok = fields::is_true(deps_.control->control(kViewer, "restart", kActor), "ok");
        return {"viewer", ok, ok ? "稼働中の ExView を更新しました" : "ExView の再起動に失敗しました。サービスログを確認してください"};
    }

    /** A status question; the answer only when it is ok. */
    [[nodiscard]] Json ask(local_control::Target target, std::chrono::milliseconds timeout) const {
        local_control::RequestInput input;
        input.target = std::move(target);
        input.action = "status";
        input.actor = kActor;
        local_control::ClientOptions options;
        options.timeout = timeout;
        Json response = deps_.control->request(input, options);
        return fields::is_true(response, "ok") ? std::move(response) : Json(nullptr);
    }

    [[nodiscard]] bool backend_ready() const {
        try {
            const auto status = local_control::payload_of(ask(local_control::Target::excubitor(), std::chrono::seconds(2)), "excubitor-status");
            return status && fields::text_or_empty(*status, "state") == "running" && fields::number(*status, "pid") == static_cast<double>(deps_.own_pid);
        } catch (const std::exception&) {
            return false;  // nobody holds the pipe while the supervisor is replaced; the wait below has an end
        }
    }

    void wait_for(const std::function<bool()>& check) const {
        const auto deadline = std::chrono::steady_clock::now() + deps_.timeout;
        while (!stopping_ && std::chrono::steady_clock::now() < deadline) {
            if (check()) return;
            std::this_thread::sleep_for(deps_.poll);
        }
        throw runtime_error(stopping_ ? "Self update interrupted during recovery"
                                      : "Supervisor recovery verification timed out; do not resend the update automatically");
    }

    Record& operation_;
    const std::atomic<bool>& stopping_;
    const RecoveryDeps& deps_;
    update::Progress& units_;
    std::string root_;
};

} // namespace

void recover_self(Record& operation, const std::string& expected_hash, const std::atomic<bool>& stopping, const RecoveryDeps& deps,
                  update::Progress& progress) {
    Recovery(operation, stopping, deps, progress).run(expected_hash);
}

} // namespace excubitor::operations
