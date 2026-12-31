// Domain: local-control
// LocalControlSupervisor (src/local-control/supervisor.ts) put together from the stage-3 parts:
//   start(): bind the IPC endpoint (the single-writer lock) -> resume restarts -> open the DB (the
//            supervisor's tables) -> the state file -> data/supervisor-version.json -> recover the
//            Excubitor backend (holding the "excubitor" turn before requests are let in, so a CLI
//            start/restart queues behind it) -> the catalog (refresh, reconcile, autostart, the
//            launch profile; skipped while a daily update is unfinished) -> the adopted-process
//            reaper -> the daily update (an interrupted run is recovered before it returns).
//   close(): refuse new requests -> stop the daily update -> stop the reaper -> drain the accepted operations (30 s; when
//            they do not drain, keep the endpoint and the DB and fail) -> release the endpoint ->
//            leave the backend running -> record its status -> close the DB.
// The services' environment comes from the catalog (global env, topology), config.enc, the Vault
// and the secret-agent token, read afresh for each start; Cernere's launch credential goes over
// HTTPS (Lapilli::net). While a daily update runs, every request but status is refused.
#pragma once
#include "common/env.hpp"
#include "supervisor/excubitor_backend.hpp"
#include "supervisor/supervisor_log.hpp"
#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::memory { class SummaryCatalog; }

namespace excubitor::supervisor {

struct LocalControlSupervisorOptions {
    /** The Excubitor checkout (process.cwd() of the Node service runner). */
    std::string root_dir;
    /** localControlEndpoint() when empty. */
    std::string endpoint;
    /** The process environment (env::process_reader() when null). */
    const env::Reader* env = nullptr;
    long long pid = 0;
    /** The supervisor log; null writes nothing. */
    SupervisorLog* log = nullptr;
    std::chrono::milliseconds drain_timeout{30000};
    std::chrono::milliseconds reap_interval{5000};
    /** The backend's effects (default_backend_deps when nullopt); its hooks are set here. */
    std::optional<BackendDeps> backend;
    /** loadCatalog (the runtime config and the fragments under the Ars root when empty). */
    std::function<Json()> load_catalog;
    /** The HTTPS exchange for Cernere's launch credential (lapilli::http::fetch when empty). */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    /** new Date().toISOString(). */
    std::function<std::string()> now;
};

class LocalControlSupervisor {
public:
    explicit LocalControlSupervisor(LocalControlSupervisorOptions options);
    ~LocalControlSupervisor();
    LocalControlSupervisor(const LocalControlSupervisor&) = delete;
    LocalControlSupervisor& operator=(const LocalControlSupervisor&) = delete;

    /** Blocks until the catalog is initialised. Throws when the endpoint, the DB or the state file fail. */
    void start();
    // Optional in-process reader. Bind before start; close permanently
    // invalidates existing readers. No status protocol extension.
    std::shared_ptr<const memory::SummaryCatalog> bind_summary_catalog();
    /** Throws when the accepted operations do not drain (the endpoint and the DB stay held). */
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::supervisor
