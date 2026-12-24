// Domain: local-postgres
// @spec 管制の PC の Postgres
// The Postgres programs Excubitor starts, each through the secret launcher (src/local-postgres/runners.ts): a password is in a
// file only this user can read, never an argument or a variable. What they answer is told as an SQLSTATE only, because a server's
// message can quote a value.
#pragma once

#include "common/env.hpp"
#include "secret_launcher/launch.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::local_postgres {

/** What a program gets of `env`: what Windows programs need and nothing else, since it may hold secrets of others. */
lapilli::process::EnvList program_env(const env::Reader& env);

struct RunnerContext {
    std::string bin_dir;
    const env::Reader* env = &env::process_reader();
    /** Tests. */
    std::optional<std::string> secret_dir = std::nullopt;
    /** Names the folder of temporary files; another cluster has its own, so that it never sweeps a file still in use. */
    std::string launcher_name = "pg-local";
};

/** Throws "initdb failed (exit 1): ..." */
void run_initdb(const RunnerContext& context, const std::string& data_dir, const std::string& password);

struct PsqlScript {
    int port = 0;
    /** The superuser's. */
    std::string password;
    std::string script;
    bool single_transaction = false;
};
/** Throws "psql failed (exit 3): SQLSTATE 42601". */
void run_psql_script(const RunnerContext& context, const PsqlScript& psql);

/** The SQLSTATEs in what psql, pg_dump or pg_restore printed, or what kept it from connecting; nothing else of it. */
std::string sqlstate_only(const std::string& text);

/** Keeps the first 16 KiB of what a program prints. */
class Collector {
public:
    std::function<void(std::string_view)> sink();
    [[nodiscard]] const std::string& text() const { return text_; }

private:
    std::string text_;
};

} // namespace excubitor::local_postgres
