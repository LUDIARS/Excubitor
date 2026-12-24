// Domain: http-api
// What guards this machine, started and answered for as one (stage 5h; what src/index.ts does with src/netwatch, src/dnsfilter,
// src/cf-tunnel, src/intrusion, src/security-defense and src/security-reports): the traffic watch, the blocks, the DNS filter, the
// Cloudflare broker, the guard of the public entrance and the security reports.
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "common/env.hpp"
#include "db/shared_database.hpp"
#include "dnsfilter/dns_filter.hpp"
#include "intrusion/runtime.hpp"
#include "monitor/monitor.hpp"
#include "netwatch/blocks.hpp"
#include "netwatch/netwatch.hpp"
#include "secrets/settings.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::backend {

struct GuardOptions {
    CatalogState* catalog = nullptr;
    const env::Reader* env = nullptr;
    std::string root;
    std::string logs_root;
    /** This executable and Node: never blocked. */
    std::vector<std::string> own_programs;
    long long own_pid = 0;
    monitor::Monitor* monitor = nullptr;
    db::SharedDatabase* database = nullptr;
    secrets::Settings* settings = nullptr;
    vault::SharedVault* vault = nullptr;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Thread-safety: thread-safe (the routes), except add_routes(), start() and stop(), which are the owner's. Reentrancy: never stop() from `failed`, it waits for that thread. */
class Guards {
public:
    /** Throws when the settings of the public entrance are wrong. */
    explicit Guards(GuardOptions options);
    ~Guards();

    void add_routes(ApiRouter& router);
    /** The public entrance starts in the background; `failed` is told why it could not. */
    void start(std::function<void(const std::string& error)> failed);
    void stop();

private:
    [[nodiscard]] std::function<void(int level, const std::string& message, const lapilli::Json& fields)> logger(const char* name) const;
    [[nodiscard]] netwatch::NetwatchOptions netwatch_options() const;
    [[nodiscard]] netwatch::BlockOptions block_options() const;
    [[nodiscard]] dnsfilter::DnsFilterOptions filter_options();
    [[nodiscard]] intrusion::RuntimeOptions entrance_options();
    [[nodiscard]] std::vector<std::string> allowed_hosts() const;
    [[nodiscard]] lapilli::Json vault_values(const std::vector<std::string>& names) const;

    GuardOptions options_;
    netwatch::Netwatch netwatch_;
    netwatch::Blocks blocks_;
    dnsfilter::DnsFilter filter_;
    intrusion::Runtime entrance_;
    std::thread starting_;
};

} // namespace excubitor::backend
