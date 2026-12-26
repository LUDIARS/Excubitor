// Domain: http-api
// The computing jobs on AWS (src/aws-compute/router.ts), only for programs on this machine:
//   GET /api/v1/aws-compute/targets, PUT / DELETE /targets/:id, GET /orphans
//   POST / GET /jobs, GET /jobs/:id, POST /jobs/:id/cancel
// and the loop behind them (src/aws-compute/runtime.ts). Nothing here asks AWS while answering.
#pragma once

#include "aws_compute/credentials.hpp"
#include "aws_compute/worker.hpp"
#include "backend/api_router.hpp"
#include "monitor/periodic.hpp"

namespace excubitor::backend {

struct AwsComputeOptions {
    db::SharedDatabase* database = nullptr;
    aws_compute::CredentialSource::Values vault;
    aws_compute::AwsTransport transport;
    /** False in safe mode: nothing new is started, what runs is still looked after. */
    std::function<bool()> allow_launch;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

class AwsCompute {
public:
    explicit AwsCompute(AwsComputeOptions options);

    void add_routes(ApiRouter& router);
    /** One turn of the loop (tests call it themselves). */
    void step();
    void start() { loop_.start(); }
    /** Waits for the turn in progress. */
    void stop() { loop_.stop(); }

    /** For aws_compute::JobChains. */
    aws_compute::ComputeRegistry& registry() { return registry_; }
    aws_compute::JobJournal& journal() { return journal_; }
    [[nodiscard]] bool configured() const { return credentials_.configured(); }

private:
    LocalResponse put_target(const ApiRequest& request);
    LocalResponse submit(const ApiRequest& request);
    LocalResponse list_jobs(const ApiRequest& request);

    AwsComputeOptions options_;
    aws_compute::ComputeRegistry registry_;
    aws_compute::JobJournal journal_;
    aws_compute::CredentialSource credentials_;
    aws_compute::ComputeWorker worker_;
    aws_compute::OrphanSweep sweep_;
    monitor::PeriodicTask loop_;
};

} // namespace excubitor::backend
