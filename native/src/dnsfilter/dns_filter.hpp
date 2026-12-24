// Domain: dns-filter
// The DNS filter put together (src/dnsfilter/runtime.ts, rule-service.ts): every 5 s the settings are read again, and the rules
// people added, their ends and the sockets follow them. A setting that turns bad while the filter listens changes nothing but
// what is told about it: this machine asks here for every name, so it must go on answering.
#pragma once

#include "dnsfilter/query_log.hpp"
#include "dnsfilter/server.hpp"
#include "dnsfilter/settings.hpp"
#include "monitor/periodic.hpp"
#include "netwatch/entry_file.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {

struct DnsFilterOptions {
    std::function<lapilli::Json()> catalog;
    const env::Reader* env = nullptr;
    std::string root;
    netwatch::EntryFileDeps entries;
    std::function<void(const std::string& name, const std::vector<std::string>& addresses)> on_answer;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

struct DnsFilterStatus {
    /** off, starting, running or failed */
    std::string state = "off";
    std::optional<std::string> reason;
    /** The settings turned bad while it listens on the earlier ones. */
    std::optional<std::string> config_error;
    std::vector<std::string> listen;
    std::optional<std::string> upstream;
    QueryCounters counters;
    int in_flight = 0;
    /** How many rules: from the API, fixed, encrypted DNS, allowed. */
    std::size_t api_rules = 0;
    std::size_t config_rules = 0;
    std::size_t doh_rules = 0;
    std::size_t allowed_rules = 0;
};

/** Thread-safety: thread-safe, except start() and stop(), which are the owner's. Reentrancy: never stop() from DnsFilterOptions, it waits for that thread. */
class DnsFilter {
public:
    explicit DnsFilter(DnsFilterOptions options);
    ~DnsFilter();

    void start();
    void stop();
    void reconcile();

    [[nodiscard]] DnsFilterStatus status() const;
    [[nodiscard]] std::vector<QueryRecord> queries(std::size_t limit, const std::function<bool(const QueryRecord&)>& wanted) const;

    struct Rules {
        /** ok, disabled or failed */
        std::string state;
        std::optional<std::string> reason;
        std::vector<netwatch::TimedEntry> rules;
    };
    [[nodiscard]] Rules rules() const;
    netwatch::EntryChange add_rule(const std::string& domain, const std::string& reason, std::optional<double> ttl_minutes, const std::string& actor);
    netwatch::EntryChange remove_rule(const std::string& id);

private:
    [[nodiscard]] Decision decide(const std::string& name);
    void open_server(const ServerSettings& settings);
    /** Why the rules cannot be changed. */
    [[nodiscard]] std::optional<std::string> not_ready() const;

    DnsFilterOptions options_;
    netwatch::EntryFile entries_;
    mutable std::mutex mutex_;
    std::optional<RuleSettings> rule_settings_;
    std::string disabled_reason_ = "読み込み中";
    RuleBook book_;
    /** The rules `book_` was made from. */
    std::optional<long long> book_revision_;
    QueryLog log_;
    std::string state_ = "off";
    std::optional<std::string> reason_;
    std::optional<std::string> config_error_;
    /** The settings of `server_`, or of the last try. */
    std::optional<ServerSettings> server_settings_;
    /** Only the reconcile task changes it; it is destroyed without the lock, since its thread takes it. */
    std::shared_ptr<Server> server_;
    monitor::PeriodicTask task_;
};

} // namespace excubitor::dnsfilter
