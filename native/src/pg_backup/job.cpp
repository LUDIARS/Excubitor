// Domain: pg-backup
#include "pg_backup/job.hpp"

#include "common/json_fields.hpp"
#include "pg_backup/format.hpp"
#include "pg_backup/policy.hpp"

#include <lapilli/text.hpp>

#include <stdexcept>

namespace excubitor::pg_backup {

JobSettings job_settings(const env::Reader& env) {
    JobSettings settings;
    settings.retention_days = retention_days(env);
    std::vector<std::string> shorter;
    for (const auto& period : retention_violations(settings.retention_days, env)) {
        shorter.push_back(period.database + ": " + period.what + " (" + std::to_string(period.days) + " days)");
    }
    if (!shorter.empty()) {
        throw std::runtime_error("PG_BACKUP_RETENTION_DAYS=" + std::to_string(settings.retention_days) + " is longer than the retention of data in the backup: " + lapilli::text::js_join(shorter, "; "));
    }
    settings.key = parse_key(env.get(kKeyEntry).value_or(""));
    settings.minute = schedule_minute(env);
    const auto reader = parse_reader_url(env.get(kReaderUrlEntry).value_or(""));
    settings.reader_password = reader.password;
    settings.reader_port = reader.port;
    return settings;
}

Job::Job(JobDeps deps) : deps_(std::move(deps)) {
    const lapilli::Json generations = list_generations(deps_.paths.generations_dir);
    if (!generations.empty()) last_run_ = parse_stamp(fields::text_or_empty(generations[0], "stamp"));
}

void Job::prune() {
    const auto pruned = prune_generations(deps_.paths.generations_dir, deps_.settings.retention_days, deps_.now_ms());
    if (!pruned.removed.empty()) deps_.log("removed " + std::to_string(pruned.removed.size()) + " generation(s) older than " + std::to_string(deps_.settings.retention_days) + " days");
    if (!pruned.failed.empty()) deps_.log("could not remove " + std::to_string(pruned.failed.size()) + " expired generation(s); retrying on the next check");
}

void Job::tick() {
    try {
        prune();
        if (!backup_due(deps_.now_ms(), deps_.settings.minute, last_run_)) return;
        last_run_ = deps_.now_ms();
        BackupOptions options;
        options.paths = deps_.paths;
        options.password = deps_.settings.reader_password;
        options.port = deps_.settings.reader_port;
        options.key = deps_.settings.key;
        options.retention_days = deps_.settings.retention_days;
        options.now_ms = deps_.now_ms;
        const auto result = take_backup(deps_.tools, options);
        std::vector<std::string> parts;
        for (const auto& database : result.databases) parts.push_back(database.name + " " + std::to_string(database.bytes) + " bytes, " + std::to_string(database.tables) + " tables");
        deps_.log("generation " + result.stamp + ": " + lapilli::text::js_join(parts, "; "));
        prune();
    } catch (const std::exception& error) {
        deps_.log(std::string("backup failed: ") + error.what());
    }
}

} // namespace excubitor::pg_backup
