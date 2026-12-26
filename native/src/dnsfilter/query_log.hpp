// Domain: dns-filter
// The last questions and how many there were (src/dnsfilter/query-log.ts). In memory only: which names someone looks up is
// close to what they read, so it is written to no file and no database.
#pragma once

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {

struct QueryRecord {
    long long at_ms = 0;
    std::string client;
    /** udp or tcp */
    std::string transport;
    std::string name;
    std::string type;
    /** allowed, blocked or failed */
    std::string action;
    std::optional<std::string> rule;
    std::optional<std::string> source;
    int code = 0;
    /** Why it failed. */
    std::optional<std::string> detail;
    long long elapsed_ms = 0;
};

struct QueryCounters {
    long long total = 0;
    long long allowed = 0;
    long long blocked = 0;
    long long failed = 0;
    /** Not answered: from outside the allowed networks. These two are not in the list. */
    long long refused = 0;
    long long malformed = 0;
};

class QueryLog {
public:
    explicit QueryLog(std::size_t most) : most_(most) {}

    void resize(std::size_t most) {
        most_ = most;
        trim();
    }
    void add(QueryRecord record) {
        ++counters.total;
        ++(record.action == "allowed" ? counters.allowed : record.action == "blocked" ? counters.blocked : counters.failed);
        records_.push_back(std::move(record));
        trim();
    }
    /** Newest first. */
    [[nodiscard]] std::vector<QueryRecord> recent(std::size_t limit, const std::function<bool(const QueryRecord&)>& wanted) const {
        std::vector<QueryRecord> out;
        for (auto record = records_.rbegin(); record != records_.rend() && out.size() < limit; ++record) {
            if (wanted(*record)) out.push_back(*record);
        }
        return out;
    }

    QueryCounters counters;

private:
    void trim() {
        while (records_.size() > most_) records_.pop_front();
    }
    std::size_t most_;
    std::deque<QueryRecord> records_;
};

} // namespace excubitor::dnsfilter
