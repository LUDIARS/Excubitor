// Domain: compute
// @spec 投入と照会
// What Concordia asks of the AWS jobs over the connection between services (spec/interface/aws-compute.md): aws.job.submit as a
// chain that ends once the job is known to run, and the short ones, aws.job.read, aws.job.cancel and aws.target.list.
#pragma once

#include "aws_compute/job_journal.hpp"
#include "chain/chain_work.hpp"
#include "chain/own_contract.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <vector>

namespace excubitor::aws_compute {

struct JobChainsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    ComputeRegistry* registry = nullptr;
    JobJournal* journal = nullptr;
    /** The Vault has AWS's credentials. */
    std::function<bool()> configured;
    /** False in safe mode. */
    std::function<bool()> allow_launch;
    /** The service may use these operations at all. */
    std::function<bool(const std::string& service)> permitted;
    std::function<std::int64_t()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    /** Between two looks at the journal, which the loop writes. */
    std::chrono::milliseconds look_every{250};
};

/** For ServiceChains. */
portus::ChainOperation job_chain_declaration();

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: JobChainsDeps is called without a lock held. */
class JobChains {
public:
    explicit JobChains(JobChainsDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. This object is used until the node stopped. */
    [[nodiscard]] std::vector<celeritas::Operation> operations();
    /** After the node. The jobs go on; their chains end as `interrupted` after the next start. */
    void stop() { work_.stop(); }

private:
    void submit(const celeritas::Request& request, const celeritas::Reply& reply);
    void read(const portus::Json& params, const celeritas::Reply& reply) const;
    void cancel(const portus::Json& params, const celeritas::Reply& reply) const;
    void targets(const portus::Json& params, const celeritas::Reply& reply) const;
    void follow(const portus::ChainKey& key, const SubmitJob& job, std::int64_t until_ms, const std::atomic<bool>& stopping) const;

    const JobChainsDeps deps_;
    chain::ChainWork work_;
};

} // namespace excubitor::aws_compute
