// Domain: pg-backup
// The nightly job (src/pg-backup/job.ts, run.ts): `ex-native service pg-backup` asks it every few minutes. It removes what is past its age and
// takes the night's backup once the time has come.
#pragma once

#include "pg_backup/transfer.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::pg_backup {

struct JobSettings {
    long long retention_days = 0;
    int minute = 0;
    std::string key;
    std::string reader_password;
    int reader_port = 0;
};
/** Throws, and the job does not start, when a generation would outlive data in it, or for a time, key or address that will not do. */
JobSettings job_settings(const env::Reader& env);

struct JobDeps {
    JobSettings settings;
    Paths paths;
    Tools tools;
    std::function<long long()> now_ms;
    std::function<void(const std::string& line)> log;
};

class Job {
public:
    explicit Job(JobDeps deps);
    /** Never throws. */
    void tick();

private:
    void prune();

    JobDeps deps_;
    /** When the last run began, good or bad. */
    std::optional<long long> last_run_;
};

} // namespace excubitor::pg_backup
