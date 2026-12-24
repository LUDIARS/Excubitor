// Domain: network-watch
// Addresses and programs people had blocked (src/netwatch/block-target.ts, block-settings.ts, firewall-sync-status.ts,
// block-runtime.ts). This process only writes what is wanted into a file; a task with administrator rights puts
// it into the Windows firewall and writes back how far it got (scripts/netwatch-firewall-sync.ps1, which checks the
// targets again). Windows only.
#pragma once

#include "common/env.hpp"
#include "monitor/periodic.hpp"
#include "netwatch/address.hpp"
#include "netwatch/entry_file.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::netwatch {

/** What is never blocked: without it Excubitor, the other nodes or Windows itself would stop. */
struct Protection {
    std::vector<CidrRange> ranges;
    /** Names of executables and whole paths, lower case. */
    std::set<std::string> programs;
    std::set<std::string> program_paths;
};
/** The fixed ones and the configured ones. Throws std::runtime_error for a range that cannot be read. */
Protection build_protection(const std::vector<std::string>& extra_ranges, const std::vector<std::string>& extra_programs,
                            const std::vector<std::string>& own_programs);

struct BlockTarget {
    /** "203.0.113.0/24" or an absolute path; empty when refused. */
    std::string value;
    std::string refusal;
};
/** validateBlockTarget: `kind` is address or program. */
BlockTarget check_block_target(const std::string& kind, const std::string& value, const Protection& protection);

struct SyncStatus {
    /** ok, missing, stale or error */
    std::string state;
    std::optional<std::string> reason;
    std::optional<long long> synced_at_ms;
    std::set<std::string> applied;
    std::map<std::string, std::string> rejected;
};
/** interpretSyncStatus: what the task last wrote; nullopt when there is no file. */
SyncStatus read_sync_status(const std::optional<std::string>& text, long long now_ms, long long stale_after_ms);
/** enforcementOf: applied, rejected (with the reason) or pending. */
struct Enforcement {
    std::string state = "pending";
    std::optional<std::string> reason;
};
Enforcement enforcement_of(const std::string& id, const std::optional<SyncStatus>& sync);

struct BlockOptions {
    std::function<lapilli::Json()> catalog;
    const env::Reader* env = nullptr;
    std::string root;
    /** The programs of this process; never blocked. */
    std::vector<std::string> own_programs;
    EntryFileDeps entries;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
#ifdef _WIN32
    bool windows = true;
#else
    bool windows = false;
#endif
};

/** Thread-safety: thread-safe, except start() and stop(), which are the owner's. Reentrancy: never stop() from BlockOptions, it waits for that thread. */
class Blocks {
public:
    explicit Blocks(BlockOptions options);

    void start();
    void stop();
    /** Reads the settings, the file of the blocks and drops the ended ones (every 30 s on its own). */
    void reconcile();
    /** Reads what the task wrote (every 15 s on its own). */
    void refresh_status();

    struct Overview {
        /** ok, disabled or failed */
        std::string state;
        std::optional<std::string> reason;
        std::optional<SyncStatus> sync;
        std::vector<TimedEntry> blocks;
    };
    [[nodiscard]] Overview overview() const;
    EntryChange add(const std::string& kind, const std::string& value, const std::string& reason, std::optional<double> ttl_minutes, const std::string& actor);
    EntryChange remove(const std::string& id);

private:
    struct Settings {
        std::string file;
        std::string status_file;
        std::size_t most = 0;
        long long default_ttl_ms = 0;
        long long max_ttl_ms = 0;
        Protection protection;
    };
    [[nodiscard]] Settings resolve(const lapilli::Json& config) const;
    [[nodiscard]] std::optional<Settings> settings(std::optional<std::string>& reason) const;

    BlockOptions options_;
    EntryFile entries_;
    mutable std::mutex mutex_;
    std::optional<Settings> settings_;
    std::string disabled_reason_ = "読み込み中";
    std::optional<SyncStatus> sync_;
    monitor::PeriodicTask reconcile_task_;
    monitor::PeriodicTask status_task_;
};

} // namespace excubitor::netwatch
