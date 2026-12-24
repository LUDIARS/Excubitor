// Domain: network-watch
// Entries people add through the API that end on their own (src/netwatch/block-registry.ts and block-service.ts,
// src/dnsfilter/rule-registry.ts and rule-service.ts). A JSON file holds them, so they outlive a restart. One that cannot be read
// takes no change: it would be written over, and its entries lost without a word.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

struct TimedEntry {
    std::string id;
    /** Blocks only: address or program. */
    std::string kind;
    /** What it is about: a range, a program, a domain. */
    std::string value;
    std::string reason;
    /** Who or what added it (x-excubitor-actor). */
    std::string created_by;
    long long created_at_ms = 0;
    /** Unset: it stays until it is removed. */
    std::optional<long long> expires_at_ms;
};

/** How the file is written and what is said about it. */
struct EntryFileFormat {
    /** "excubitor-netwatch-blocks" */
    std::string format;
    /** "blocks" */
    std::string list_key;
    /** "value" */
    std::string value_key;
    /** The values of `kind`; empty when entries have none. */
    std::vector<std::string> kinds;
    /** Whether an entry may have no end. */
    bool may_stay = false;
    /** "遮断ファイル" */
    std::string file_name;
    /** "同じ対象の遮断が期限内にある" */
    std::string duplicate;
    /** "遮断は" (... 256 件まで) */
    std::string subject;
    /** "その遮断は無い" */
    std::string missing;
};

struct EntryChange {
    /** The entry added or removed. */
    std::optional<TimedEntry> entry;
    /** 400, 404, 409 or 503 with `error`. */
    int status = 200;
    std::string error;
    /** The one that is in the way of a new one. */
    std::optional<TimedEntry> existing;
};

struct EntryFileDeps {
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: EntryFileDeps is called with the lock held and must not call back. */
class EntryFile {
public:
    EntryFile(EntryFileFormat format, EntryFileDeps deps) : format_(std::move(format)), deps_(std::move(deps)) {}

    /** Reads the file, once a path: later calls with the same one do nothing. */
    void use(const std::string& path);
    /** Why the entries cannot be changed; unset when all is well. */
    [[nodiscard]] std::optional<std::string> failure() const;
    /** Those that have not ended; without an end first, then the next to end first. */
    [[nodiscard]] std::vector<TimedEntry> list() const;
    /** Goes up with each change. */
    [[nodiscard]] long long revision() const;

    /** The value is compared without upper and lower case. */
    EntryChange add(TimedEntry entry, std::optional<long long> ttl_ms, std::size_t most);
    EntryChange remove(const std::string& id);
    /** Takes out the ended ones. Throws when the file cannot be written; they then stay until the next time. */
    void expire();

private:
    [[nodiscard]] std::vector<TimedEntry> active() const;
    [[nodiscard]] std::vector<TimedEntry> parse(const std::string& text) const;
    [[nodiscard]] std::string render(const std::vector<TimedEntry>& entries) const;
    /** Writes them and only then takes them over. */
    void store(std::vector<TimedEntry> entries);
    EntryChange commit(std::vector<TimedEntry> entries, TimedEntry changed);

    EntryFileFormat format_;
    EntryFileDeps deps_;
    mutable std::mutex mutex_;
    std::string path_;
    std::vector<TimedEntry> entries_;
    std::optional<std::string> failure_;
    long long revision_ = 0;
};

/** The file's text, nullopt when there is none. Throws std::runtime_error when it cannot be read or is longer than 1 MiB. */
std::optional<std::string> read_small_file(const std::string& path);

} // namespace excubitor::netwatch
