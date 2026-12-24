// Domain: test-clusters
// The Postgres for tests (src/pg-test, SPEC-EX-TEST-CLUSTERS), made from nothing at every start with the programs installed for
// pg-local. Its superuser's password lives only while it starts; afterwards nobody can sign in as one.
#pragma once

#include "common/env.hpp"
#include "process/piped_child.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::test_clusters {

/** The one role that signs in: it may make databases and nothing else. */
inline constexpr const char* kRole = "ludiars_test";
/** The database it signs in to for CREATE and DROP DATABASE. */
inline constexpr const char* kMaintenanceDatabase = "postgres";
/** Vault secret bound to pg-test: the role's SCRAM verifier. pg-test never has the password. */
inline constexpr const char* kVerifierEntry = "PG_TEST_ROLE_VERIFIER";

/** The role's SQL. Throws unless `verifier` has exactly that shape, so that a Vault value cannot carry SQL; it is never quoted. */
std::string role_script(const std::string& verifier);

struct PgTestOptions {
    int port = 0;
    const env::Reader* env = &env::process_reader();
    std::function<void(std::string_view text)> out;
    std::function<void(std::string_view text)> err;
    std::chrono::milliseconds ready_timeout{60'000};
    /** Tests; initdb and psql get folders of their own in it. */
    std::optional<std::string> secret_dir = std::nullopt;
};

/** EXCUBITOR_PG_TEST_ROOT, or %LOCALAPPDATA%\LUDIARS\pg-test */
std::string root(const env::Reader& env);

class PgTest {
public:
    /** Ends a server left on this data folder, removes the folder, runs initdb, starts Postgres and makes the role. Throws. */
    explicit PgTest(const PgTestOptions& options);
    /** Stops it. */
    ~PgTest();

    std::optional<process::ChildExit> wait(std::chrono::milliseconds limit);
    /** `pg_ctl stop -m fast`; ends the server when that fails. */
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::test_clusters
