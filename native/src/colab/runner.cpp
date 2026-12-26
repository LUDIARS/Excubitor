// Domain: compute
#include "colab/runner.hpp"

#include "colab/files.hpp"
#include "common/json_fields.hpp"

#include <algorithm>
#include <stdexcept>

namespace excubitor::colab {
namespace {

constexpr long long kReleaseMs = 60'000;

} // namespace

Runner::Runner(RunnerOptions options) : options_(std::move(options)), cli_(options_.run, options_.now_ms) {}

Runner::~Runner() {
    if (recovery_) recovery_->stop();
    if (worker_.joinable()) worker_.join();
}

bool Runner::enabled() const { return fields::is_true(options_.site, "enabled"); }

void Runner::start() {
    recovery_ = std::make_unique<monitor::PeriodicTask>(monitor::PeriodicOptions{
        [this] { recover(); }, [every = options_.recover_every] { return every; },
        [this](const std::string&) { options_.log(50, "Colab journal unavailable during recovery", Json::object()); }});
    recovery_->start();
}

bool Runner::stop(std::chrono::milliseconds limit) {
    closing_ = true;
    if (recovery_) recovery_->stop();
    {
        std::lock_guard turn(turn_);
        if (const auto job = options_.journal->active()) {
            if (job->outcome().empty()) (void)set_stop_reason(*job, "interrupted");
            if (!interrupt(job->id())) recover_now();
        }
    }
    std::unique_lock lock(mutex_);
    const auto idle = [this] { return work_ == nullptr; };
    if (changed_.wait_for(lock, limit, idle)) return true;
    give_up_ = true;
    changed_.wait(lock, idle);
    return false;
}

bool Runner::interrupt(const std::string& id) {
    std::lock_guard lock(mutex_);
    if (!work_ || work_->id != id) return false;
    work_->stop = true;
    return true;
}

bool Runner::probe() {
    if (!enabled() || closing_ || !options_.allow_launch()) return false;
    try {
        return is_private_folder(fields::text_or_empty(options_.site, "jobRoot")) && cli_.ready(options_.site);
    } catch (const std::exception&) {
        return false;
    }
}

bool Runner::ready() {
    std::unique_lock lock(mutex_);
    if (probing_) {
        changed_.wait(lock, [this, before = probes_] { return probes_ != before; });
        return ready_;
    }
    probing_ = true;
    lock.unlock();
    const bool result = probe();
    lock.lock();
    ready_ = result;
    probing_ = false;
    ++probes_;
    changed_.notify_all();
    return result;
}

Runner::Submission Runner::submit(const Json& request) {
    const auto refused = [](int status, const char* error) {
        Submission submission;
        submission.status = status;
        submission.error = error;
        return submission;
    };
    const Json& site = options_.site;
    if (!enabled() || !fields::is_true(request, "ownerStart") || fields::text(request, "ownerId") != fields::text(site, "ownerId")) return refused(403, "colab_start_not_allowed");
    if (auto existing = options_.journal->by_key(fields::text_or_empty(request, "idempotencyKey"))) {
        if (existing->text("fingerprint") != fingerprint(request)) return refused(409, "colab_idempotency_conflict");
        Submission again;
        again.job = std::move(existing);
        return again;
    }
    if (options_.journal->active()) return refused(409, "colab_site_busy");
    const Json* program = fields::member(site["programs"], fields::text_or_empty(request, "programId").c_str());
    if (program == nullptr || (*program)["sourceRevision"] != request["sourceRevision"] || (*program)["sha256"] != request["programSha256"] || (*program)["gpu"] != request["gpu"]) {
        return refused(400, "colab_program_mismatch");
    }
    const long long wanted = request["deadlineAt"].get<long long>();
    if (wanted <= options_.now_ms()) return refused(400, "colab_deadline_elapsed");
    if (!ready() || closing_ || !options_.allow_launch()) return refused(503, "colab_not_ready");
    const long long now = options_.now_ms();
    if (wanted <= now) return refused(400, "colab_deadline_elapsed");
    Json cli = Json::object();
    for (const char* key : {"cliPath", "jobRoot", "osUser"}) cli[key] = site[key];
    std::lock_guard turn(turn_);
    auto reserved = options_.journal->reserve(request, cli, *program, now, std::min(wanted, now + site["maxRuntimeSeconds"].get<long long>() * 1000));
    if (!reserved.job) return refused(409, reserved.conflict ? "colab_idempotency_conflict" : "colab_site_busy");
    if (reserved.created) begin(reserved.job->id(), [this, job = *reserved.job](const std::atomic<bool>& stop) { execute(job, stop); });
    Submission submission;
    submission.job = std::move(reserved.job);
    submission.created = reserved.created;
    return submission;
}

std::optional<Job> Runner::cancel(const std::string& id) {
    std::lock_guard turn(turn_);
    const auto job = options_.journal->get(id);
    if (!job || job->phase() == "released") return job;
    const Job stopped = job->outcome().empty() ? set_stop_reason(*job, "cancelled") : *job;
    if (!interrupt(id)) recover_now();
    return stopped;
}

void Runner::begin(const std::string& id, std::function<void(const std::atomic<bool>& stop)> work) {
    std::unique_lock lock(mutex_);
    // The last one has written "released" and is just leaving.
    changed_.wait(lock, [this] { return work_ == nullptr; });
    if (worker_.joinable()) worker_.join();
    const auto current = work_ = std::make_shared<Work>();
    current->id = id;
    worker_ = std::thread([this, current, work = std::move(work)] {
        try {
            work(current->stop);
        } catch (const std::exception&) {
            options_.log(50, "Colab lifecycle work failed; recovery will retry release", Json{{"jobId", current->id}});
        }
        std::lock_guard done(mutex_);
        work_.reset();
        changed_.notify_all();
    });
}

void Runner::recover() {
    std::lock_guard turn(turn_);
    recover_now();
}

void Runner::recover_now() {
    {
        std::lock_guard lock(mutex_);
        if (work_) return;
    }
    const auto job = options_.journal->active();
    if (!job) return;
    begin(job->id(), [this, left = *job](const std::atomic<bool>&) {
        const Job current = options_.journal->get(left.id()).value_or(left);
        if (current.phase() == "released") return;
        const Job stopped = current.outcome().empty() ? set_stop_reason(current, current.deadline() <= options_.now_ms() ? "deadline" : "interrupted") : current;
        release(update(current.id(), Json{{"outcome", stopped.outcome().empty() ? stopped.stop_reason() : stopped.outcome()}}));
    });
}

void Runner::run_program(const Job& job, const Signal& signal, std::string& outcome) {
    const auto check = [&] {
        if (signal.aborted(options_.now_ms())) throw std::runtime_error("aborted");
    };
    const std::string program = stage_program(job);
    check();
    if (!options_.allow_launch()) return;

    update(job.id(), Json{{"phase", "allocating"}, {"allocationAttempted", true}});
    outcome = "unknown";
    if (!cli_.allocate(job, signal)) return;
    const auto sessions = cli_.sessions(job, signal);
    const std::string endpoint = sessions ? Cli::named_endpoint(job, *sessions) : std::string();
    if (endpoint.empty() || signal.aborted(options_.now_ms())) return;

    update(job.id(), Json{{"phase", "executing"}, {"endpoint", endpoint}});
    if (!cli_.execute(job, program, signal)) return;
    check();

    outcome = "failed";
    update(job.id(), Json{{"phase", "collecting"}});
    const auto collected = collect_files(job, cli_, signal, check);
    check();
    update(job.id(), Json{{"files", collected.files}});
    outcome = collected.exit_code == 0 ? "completed" : "failed";
}

void Runner::execute(const Job& job, const std::atomic<bool>& stop) {
    std::string outcome = "failed";
    try {
        run_program(job, Signal{&stop, job.deadline()}, outcome);
    } catch (const std::exception&) {
        // What the command or the files said may hold a sign-in, code or a path of this machine: only the step and the
        // outcome are told.
    }
    Job current = options_.journal->get(job.id()).value_or(job);
    if (options_.now_ms() >= job.deadline()) current = set_stop_reason(current, "deadline");
    release(update(job.id(), Json{{"outcome", current.stop_reason().empty() ? outcome : current.stop_reason()}}));
}

Job Runner::set_stop_reason(const Job& job, const std::string& reason) {
    return job.stop_reason().empty() ? update(job.id(), Json{{"stopReason", reason}}) : job;
}

void Runner::release(const Job& job) {
    update(job.id(), Json{{"phase", "releasing"}});
    if (!fields::is_true(job.state, "allocationAttempted")) {
        update(job.id(), Json{{"phase", "released"}});
        return;
    }
    const Signal signal = Signal{&give_up_, std::nullopt}.within(options_.now_ms(), kReleaseMs);
    try {
        std::string endpoint = job.endpoint();
        if (endpoint.empty()) {
            const auto before = cli_.sessions(job, signal);
            if (before) endpoint = Cli::named_endpoint(job, *before);
            if (!endpoint.empty()) update(job.id(), Json{{"endpoint", endpoint}});
        }
        // Its name is known, so it is stopped first; looking may be slow.
        cli_.stop(job, signal);
        const auto after = cli_.sessions(job, signal);
        const bool gone = !endpoint.empty() && after &&
                          std::none_of(after->begin(), after->end(), [&endpoint](const SessionEntry& entry) { return entry.endpoint == endpoint; });
        if (gone) {
            update(job.id(), Json{{"phase", "released"}});
            return;
        }
    } catch (...) {
        update(job.id(), Json{{"phase", "release_unknown"}});
        throw;
    }
    update(job.id(), Json{{"phase", "release_unknown"}});
}

} // namespace excubitor::colab
