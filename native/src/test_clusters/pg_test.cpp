// Domain: test-clusters
#include "test_clusters/pg_test.hpp"

#include "common/node_path.hpp"
#include "local_postgres/cluster.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/runners.hpp"
#include "local_postgres/setup.hpp"
#include "secret_launcher/launch.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>

#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <thread>

namespace excubitor::test_clusters {
namespace {

namespace pg = local_postgres;

/** `pg_ctl stop`; false when nothing was running. It checks that the pid is a server of this very folder. */
bool pg_ctl_stop(const std::string& bin_dir, const std::string& data_dir, const char* mode, const env::Reader& env) {
    lapilli::process::Spec spec;
    spec.argv = {node_path::join(bin_dir, "pg_ctl.exe"), "stop", "-D", data_dir, "-m", mode, "-w", "-t", "30"};
    spec.env_mode = lapilli::process::EnvMode::replace;
    spec.env = pg::program_env(env);
    return lapilli::process::run(spec).ok();
}

/** A wrapper that died alone may have left its server. */
void clear_previous(const std::string& bin_dir, const std::string& data_dir, const env::Reader& env) {
    if (pg::path_exists(node_path::join(data_dir, "postmaster.pid"))) (void)pg_ctl_stop(bin_dir, data_dir, "immediate", env);
    std::error_code error;
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::filesystem::remove_all(lapilli::fs::from_utf8(data_dir), error);
        if (!error) return;
        // Windows lets go of the last files a moment after the server's end.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    throw std::runtime_error("the previous test cluster could not be removed: " + error.message());
}

} // namespace

std::string role_script(const std::string& verifier) {
    static const std::regex kShape(R"(SCRAM-SHA-256\$[0-9]{4,7}:[A-Za-z0-9+/]{22}==\$[A-Za-z0-9+/]{43}=:[A-Za-z0-9+/]{43}=)");
    if (!std::regex_match(verifier, kShape)) {
        throw std::runtime_error(std::string(kVerifierEntry) + " is missing or is not a SCRAM-SHA-256 verifier; run `npm run test-clusters -- credentials`");
    }
    const std::string role = kRole;
    return "CREATE ROLE " + role + " LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT PASSWORD '" + verifier + "';\n" +
           "REVOKE CONNECT, TEMPORARY ON DATABASE " + kMaintenanceDatabase + " FROM PUBLIC;\n" +
           "REVOKE CONNECT, TEMPORARY ON DATABASE template1 FROM PUBLIC;\n" +
           "GRANT CONNECT ON DATABASE " + kMaintenanceDatabase + " TO " + role + ";\n";
}

std::string root(const env::Reader& env) {
    return env.get("EXCUBITOR_PG_TEST_ROOT").value_or(node_path::join(secret_launcher::local_app_data(env), "LUDIARS/pg-test"));
}

struct PgTest::Impl {
    std::string bin_dir;
    std::string data_dir;
    const env::Reader* env = nullptr;
    std::mutex mutex;
    std::condition_variable ended;
    std::optional<process::ChildExit> exit;
    std::unique_ptr<process::PipedChild> server;

    std::optional<process::ChildExit> wait(std::chrono::milliseconds limit) {
        std::unique_lock lock(mutex);
        ended.wait_for(lock, limit, [this] { return exit.has_value(); });
        return exit;
    }
    void start(const PgTestOptions& options) {
        process::PipedChildOptions child;
        child.program = node_path::join(bin_dir, "postgres.exe");
        child.args = {"-D", data_dir};
        child.env = pg::program_env(*env);
        child.on_output = options.out;
        child.on_error = options.err;
        child.on_exit = [this](const process::ChildExit& result) {
            std::lock_guard lock(mutex);
            exit = result;
            ended.notify_all();
        };
        server = std::make_unique<process::PipedChild>(std::move(child));
        server->start();
    }
    void await_ready(int port, std::chrono::milliseconds timeout) {
        const auto ready = secret_launcher::tcp_ready(port);
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (!ready()) {
            if (wait(std::chrono::milliseconds(200))) throw std::runtime_error("postgres exited before it accepted connections");
            if (std::chrono::steady_clock::now() >= until) throw std::runtime_error("postgres did not accept connections within " + std::to_string(timeout.count()) + " ms");
        }
    }
    void stop() {
        if (!server || wait(std::chrono::milliseconds(0))) return;
        if (!pg_ctl_stop(bin_dir, data_dir, "fast", *env)) server->kill();
        while (!wait(std::chrono::seconds(1))) {}
    }
};

PgTest::PgTest(const PgTestOptions& options) : impl_(std::make_unique<Impl>()) {
    if (options.port < 1 || options.port > 65535) throw std::runtime_error("the port must come from the catalog (pg-test)");
    impl_->env = options.env;
    impl_->bin_dir = pg::paths(*options.env).bin_dir;
    impl_->data_dir = node_path::join(root(*options.env), "data");
    for (const char* tool : {"postgres.exe", "initdb.exe", "pg_ctl.exe", "psql.exe"}) {
        if (!pg::path_exists(node_path::join(impl_->bin_dir, tool))) {
            throw std::runtime_error("PostgreSQL is not installed; run `npm run local-postgres -- install` first (pg-test uses the same pinned binaries)");
        }
    }
    const std::string script = role_script(options.env->get(kVerifierEntry).value_or(""));
    secret_launcher::ensure_private_dir(root(*options.env));
    clear_previous(impl_->bin_dir, impl_->data_dir, *options.env);

    pg::RunnerContext context;
    context.bin_dir = impl_->bin_dir;
    context.env = options.env;
    context.launcher_name = "pg-test";
    const std::string password = pg::generate_password();
    if (options.secret_dir) context.secret_dir = node_path::join(*options.secret_dir, "initdb");
    pg::run_initdb(context, impl_->data_dir, password);
    pg::write_test_cluster_config(impl_->data_dir, options.port);
    try {
        impl_->start(options);
        impl_->await_ready(options.port, options.ready_timeout);
        if (options.secret_dir) context.secret_dir = node_path::join(*options.secret_dir, "psql");
        pg::PsqlScript psql;
        psql.port = options.port;
        psql.password = password;
        psql.script = script;
        psql.single_transaction = true;
        pg::run_psql_script(context, psql);
    } catch (const std::exception&) {
        impl_->stop();
        throw;
    }
}

PgTest::~PgTest() { impl_->stop(); }

std::optional<process::ChildExit> PgTest::wait(std::chrono::milliseconds limit) { return impl_->wait(limit); }

void PgTest::stop() { impl_->stop(); }

} // namespace excubitor::test_clusters
