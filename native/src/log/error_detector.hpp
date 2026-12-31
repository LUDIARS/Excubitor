// Domain: logging
// The error rules (src/log/error-detector.ts, src/auto_fix/seed.ts): every log line is held against the
// active rows of error_rules, and a hit becomes an open row of error_tasks, or counts up the one there is
// for that rule and service. The dispatch loop hands the crashes among the new rows to Concordia.
#pragma once

#include "db/shared_database.hpp"
#include "log/log_bus.hpp"

#include <lapilli/json.hpp>

#include <boost/regex.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace excubitor::log {

/** seedDefaultRules: adds the default rules whose names are not there. */
void seed_default_rules(db::Database& database, const std::function<std::string()>& new_id);

/** A rule's pattern of type "regex". Throws when it cannot be read. */
boost::regex rule_pattern(const std::string& pattern);
/** Error tasks put off until a time that has come are open again. Returns how many. */
int wake_snoozed_tasks(db::SharedDatabase& database, long long now_ms);

struct ErrorDetectorDeps {
    db::SharedDatabase* database = nullptr;
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Not thread-safe: one thread calls it (the one that publishes the lines). */
class ErrorDetector {
public:
    explicit ErrorDetector(ErrorDetectorDeps deps);
    ~ErrorDetector();
    ErrorDetector(const ErrorDetector&) = delete;
    ErrorDetector& operator=(const ErrorDetector&) = delete;

    /** Never throws. The rules are read again every 30 s. */
    void on_line(const LogLine& line);

private:
    struct Rule;
    void load_rules();
    void record_hit(const Rule& rule, const LogLine& line);

    ErrorDetectorDeps deps_;
    std::vector<Rule> rules_;
    long long loaded_at_ = 0;
};

} // namespace excubitor::log
