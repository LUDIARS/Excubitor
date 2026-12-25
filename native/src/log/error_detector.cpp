// Domain: logging
#include "log/error_detector.hpp"

#include "common/json_fields.hpp"

#include <boost/regex.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <optional>

namespace excubitor::log {
namespace {

using lapilli::Json;

constexpr long long kReloadMs = 30000;

struct DefaultRule {
    const char* name;
    const char* pattern;
    const char* type;
    const char* severity;
    const char* service_codes;
};

constexpr DefaultRule kDefaults[] = {
    {"Anatomia fatal crash", R"(\[anatomia-crash\])", "regex", "fatal", R"(["anatomia"])"},
    {"pnpm ignored builds", "ERR_PNPM_IGNORED_BUILDS", "keyword", "error", nullptr},
    {"pnpm lockfile mismatch", "ERR_PNPM_LOCKFILE_CONFIG_MISMATCH", "keyword", "error", nullptr},
    {"Node module not found", "ERR_MODULE_NOT_FOUND", "keyword", "error", nullptr},
    {"Cannot find module", "Cannot find module", "keyword", "error", nullptr},
    {"TS compile error", R"(error TS\d{4,})", "regex", "error", nullptr},
    {"Uncaught exception", R"(Uncaught\s+(?:Type)?Error)", "regex", "fatal", nullptr},
    {"ECONNREFUSED", "ECONNREFUSED", "keyword", "warn", nullptr},
    // What process_log writes into a service's error log when a start failed.
    {"Excubitor start failure", "[excubitor-start-failure]", "keyword", "error", nullptr},
};

} // namespace

struct ErrorDetector::Rule {
    std::string id;
    std::string name;
    std::string severity;
    std::optional<std::vector<std::string>> codes;
    /** keyword: the text in lower case. */
    std::string keyword;
    std::optional<boost::regex> pattern;
};

void seed_default_rules(db::Database& database, const std::function<std::string()>& new_id) {
    database.run("DELETE FROM error_rules WHERE id IS NULL");
    for (const auto& rule : kDefaults) {
        database.run(
            "INSERT INTO error_rules (id, name, pattern, pattern_type, severity, service_codes) "
            "SELECT ?1, ?2, ?3, ?4, ?5, ?6 WHERE NOT EXISTS (SELECT 1 FROM error_rules WHERE name = ?2)",
            {new_id(), std::string(rule.name), std::string(rule.pattern), std::string(rule.type), std::string(rule.severity),
             rule.service_codes == nullptr ? db::Value{} : db::Value{std::string(rule.service_codes)}});
    }
}

ErrorDetector::ErrorDetector(ErrorDetectorDeps deps) : deps_(std::move(deps)) {}
ErrorDetector::~ErrorDetector() = default;

void ErrorDetector::load_rules() {
    const std::size_t before = rules_.size();
    const auto rows = deps_.database->with([](db::Database& db) {
        return db.all("SELECT id, name, pattern, pattern_type, severity, service_codes FROM error_rules WHERE is_active = 1");
    });
    std::vector<Rule> rules;
    for (const auto& row : rows) {
        Rule rule;
        rule.id = db::as_text(row[0]).value_or("");
        rule.name = db::as_text(row[1]).value_or("");
        rule.severity = db::as_text(row[4]).value_or("");
        const std::string pattern = db::as_text(row[2]).value_or("");
        if (db::as_text(row[3]) == "keyword") rule.keyword = lapilli::text::ascii_lower(pattern);
        else {
            try {
                rule.pattern = rule_pattern(pattern);
            } catch (const std::exception& error) {
                deps_.log(40, "invalid rule pattern, skipped", Json{{"id", rule.id}, {"err", error.what()}});
                continue;
            }
        }
        const auto codes = lapilli::json::try_parse(db::as_text(row[5]).value_or("null"));
        if (codes && codes->is_array()) {
            rule.codes.emplace();
            for (const Json& code : *codes) {
                if (code.is_string()) rule.codes->push_back(code.get<std::string>());
            }
        }
        rules.push_back(std::move(rule));
    }
    rules_ = std::move(rules);
    if (rules_.size() != before) deps_.log(30, "rules loaded", Json{{"count", rules_.size()}});
}

boost::regex rule_pattern(const std::string& pattern) {
    // Perl syntax reads what JavaScript's does; it never recurses, so a long line is safe.
    return boost::regex(pattern, boost::regex::perl | boost::regex::icase);
}

int wake_snoozed_tasks(db::SharedDatabase& database, long long now_ms) {
    return database.with([now_ms](db::Database& db) {
        return db.run("UPDATE error_tasks SET state = 'open', updated_at = ?1 WHERE state = 'snoozed' AND snooze_until <= ?1", {static_cast<std::int64_t>(now_ms)});
    });
}

void ErrorDetector::on_line(const LogLine& line) {
    const long long now = deps_.now_ms();
    if (loaded_at_ == 0 || now - loaded_at_ > kReloadMs) {
        loaded_at_ = now;
        try {
            load_rules();
        } catch (const std::exception& error) {
            deps_.log(40, "rule reload failed", Json{{"err", error.what()}});
        }
    }
    std::optional<std::string> lower;
    for (const auto& rule : rules_) {
        if (rule.codes && std::find(rule.codes->begin(), rule.codes->end(), line.code) == rule.codes->end()) continue;
        try {
            if (rule.pattern) {
                if (!boost::regex_search(line.line, *rule.pattern)) continue;
            } else {
                if (!lower) lower = lapilli::text::ascii_lower(line.line);
                if (lower->find(rule.keyword) == std::string::npos) continue;
            }
            record_hit(rule, line);
        } catch (const std::exception& error) {
            deps_.log(40, "recordHit failed", Json{{"rule", rule.id}, {"err", error.what()}});
        }
    }
}

void ErrorDetector::record_hit(const Rule& rule, const LogLine& line) {
    const std::string summary = "[" + rule.name + "] " + lapilli::text::js_slice(line.line, 0, 160);
    deps_.database->transaction([&](db::Database& db) {
        const auto instances = db.all("SELECT si.id FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?1 LIMIT 1", {line.code});
        if (instances.empty()) return;
        const auto counted = db.all(
            "UPDATE error_tasks SET occurrence_count = occurrence_count + 1, last_seen_at = unixepoch() * 1000, updated_at = unixepoch() * 1000 "
            "WHERE id = (SELECT id FROM error_tasks WHERE rule_id = ?1 AND service_instance_id = ?2 AND state IN ('open','ack','snoozed') "
            "ORDER BY last_seen_at DESC, created_at DESC LIMIT 1) RETURNING id", {rule.id, instances[0][0]});
        if (!counted.empty()) return;
        db.run(
            "INSERT INTO error_tasks (id, rule_id, service_instance_id, severity, summary, log_excerpt, first_seen_at, last_seen_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, unixepoch() * 1000, unixepoch() * 1000)",
            {deps_.new_id(), rule.id, instances[0][0], rule.severity, summary, line.line});
    });
}

} // namespace excubitor::log
