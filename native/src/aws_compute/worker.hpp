// Domain: compute
// The loop over the jobs (src/aws-compute/worker.ts, orphan-sweep.ts): each step takes one job that is due and starts it, looks
// at it, or ends it; then the sweep goes one page further through what this site has running on AWS. What outlived its time is
// reported, and ended only where the target says orphanPolicy "terminate". Everything on one thread; only report() from others.
#pragma once

#include "aws_compute/job_journal.hpp"
#include "aws_compute/provider.hpp"

#include <map>
#include <mutex>

namespace excubitor::aws_compute {

class ComputeWorker {
public:
    ComputeWorker(JobJournal& journal, ComputeRegistry& registry, ProviderFactory provider, std::function<long long()> now_ms)
        : journal_(journal), registry_(registry), provider_(std::move(provider)), now_ms_(std::move(now_ms)) {}

    /** `allow_launch` is asked again right before AWS is asked to start something. */
    void step(const std::function<bool()>& allow_launch);

private:
    void launch(const ComputeJob& job, ComputeProvider& provider, const std::function<bool()>& allow_launch);
    void inspect(const ComputeJob& job, ComputeProvider& provider);

    JobJournal& journal_;
    ComputeRegistry& registry_;
    ProviderFactory provider_;
    std::function<long long()> now_ms_;
};

/** Thread-safety: thread-compatible (step() from one thread; report() from any). Reentrancy: calls back without the lock held. */
class OrphanSweep {
public:
    OrphanSweep(ComputeRegistry& registry, JobJournal& journal, ProviderFactory provider, std::function<long long()> now_ms)
        : registry_(registry), journal_(journal), provider_(std::move(provider)), now_ms_(std::move(now_ms)) {}

    /** One page, or one resource that is ended. A round begins five minutes after the last one was over. */
    void step();
    /** {completed_at, errors, expired, resources} of the last whole round, or null. */
    [[nodiscard]] Json report() const;

private:
    struct Scope {
        std::string name;
        Json target;
    };
    struct Round {
        std::string owner;
        std::map<std::string, Json> targets;
        std::vector<Scope> scopes;
        std::size_t scope = 0;
        int pages = 0;
        std::string cursor;
        std::unique_ptr<ComputeProvider> client;
        /** The page being gone through; none: ask for the next one. */
        std::optional<std::vector<Json>> page;
        std::size_t next = 0;
        Json resources = Json::array();
        long long errors = 0;
        long long expired = 0;
    };

    void begin();
    /** False when the round is over. */
    bool advance(Round& round);
    void next_scope(Round& round) const;
    /** Looks at one resource; true when AWS was asked about it. */
    bool look_at(Round& round, const Json& resource, const std::string& scope);
    bool is_orphan(const Json& resource, const std::string& owner, const std::string& scope);

    ComputeRegistry& registry_;
    JobJournal& journal_;
    ProviderFactory provider_;
    std::function<long long()> now_ms_;
    std::optional<Round> round_;
    long long next_round_ = 0;
    mutable std::mutex mutex_;
    Json last_ = nullptr;
};

} // namespace excubitor::aws_compute
