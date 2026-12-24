// Domain: update
// One run of the watch over Ergo's packages (src/update/ergo-watch/{hosts,watch-args,runner,job,config}.ts):
// `ergo_pkg watch` looks at the checkouts of the services with `ergo_watch` in the catalog, and what it found
// is told once. A scheduled task runs it (`ex-native ergo-watch --deliver`).
#pragma once

#include "process/exec_capture.hpp"
#include "update/ergo_watch/delivery.hpp"

namespace excubitor::ergo_watch {

/** loadErgoWatchConfig: `ergo_watch:` of excubitor.config.yaml with its defaults. Throws. */
Json parse_config(const Json& runtime_config);

struct CollectedHosts {
    std::vector<WatchHost> hosts;
    /** [{service, message}] */
    Json issues = Json::array();
};
/** collectWatchHosts: each checkout once, private when one of its services says so. */
CollectedHosts collect_hosts(const Json& catalog, const std::string& ars_root);

/** buildWatchArgs, with the loopback addresses of Revisor and Concordia from the catalog. */
std::vector<std::string> watch_args(const std::vector<WatchHost>& hosts, const Json& catalog, const Json& config, const std::string& state_dir,
                                    const std::string& out_dir);

struct JobInput {
    Json catalog;
    Json config;
    std::string state_dir;
    std::string ars_root;
    long long now_ms = 0;
    /** Without it nothing is sent and no state is written. */
    bool deliver = false;
    /** For `delivery: discord`. */
    Webhooks webhooks;
    std::string run_id;
    const env::Reader* env = &env::process_reader();
    process::ExecCapture exec;
    Fetch fetch;
};

struct JobResult {
    bool ok = true;
    /** What stands under --json. */
    Json told;
    /** What stands on the terminal otherwise. */
    std::string text;
};

JobResult run_job(const JobInput& input);

} // namespace excubitor::ergo_watch
