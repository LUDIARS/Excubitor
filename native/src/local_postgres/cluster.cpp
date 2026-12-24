// Domain: local-postgres
// @spec 管制の PC の Postgres
#include "local_postgres/cluster.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <stdexcept>
#include <system_error>

namespace excubitor::local_postgres {
namespace {

namespace stdfs = std::filesystem;

constexpr const char* kConf = "ludiars.conf";
constexpr const char* kInclude = "include = 'ludiars.conf'";
constexpr const char* kProvisioned =
    "the data folder is limited to the service account (provisioned); see spec/feature/local-postgres.md for changing settings after provision";

const Settings& log_settings() {
    static const Settings kSettings{
        {"logging_collector", "on"},
        {"log_destination", "'stderr'"},
        {"log_directory", "'log'"},
        // One file per weekday, written over a week later.
        {"log_filename", "'postgresql-%a.log'"},
        {"log_truncate_on_rotation", "on"},
        {"log_rotation_age", "'1d'"},
        {"log_rotation_size", "0"},
        {"log_statement", "'none'"},
        {"log_min_duration_statement", "-1"},
        {"log_parameter_max_length", "0"},
        {"log_parameter_max_length_on_error", "0"},
        {"log_min_error_statement", "'panic'"},
        // The message of an ordinary ERROR can quote the value it is about, so ERROR and WARNING go to the client only.
        {"log_min_messages", "'log'"},
        {"log_error_verbosity", "'terse'"},
        {"log_connections", "''"},
        {"log_disconnections", "off"},
    };
    return kSettings;
}

std::string conf_text(const char* managed_by, const Settings& settings) {
    std::string text = std::string("# Managed by Excubitor ") + managed_by + "\n";
    for (const auto& [name, value] : settings) text += name + " = " + value + "\n";
    return text;
}

constexpr const char* kHba =
    "# Managed by Excubitor src/local-postgres (spec/feature/local-postgres.md). Rewritten on initialize.\n"
    "# TYPE  DATABASE  USER  ADDRESS        METHOD\n"
    "host    all       all   127.0.0.1/32   scram-sha-256\n"
    "host    all       all   ::1/128        scram-sha-256\n";

/** The include comes last, so that ludiars.conf wins over the defaults. */
void ensure_include(const std::string& data_dir) {
    const auto path = lapilli::fs::from_utf8(node_path::join(data_dir, "postgresql.conf"));
    const std::string text = lapilli::fs::read_file_or_throw(path, 4u << 20);
    for (const auto& line : lapilli::text::split(text, '\n')) {
        if (lapilli::text::js_trim(line) == kInclude) return;
    }
    lapilli::fs::write_file(path, lapilli::text::js_trim_end(text) + "\n\n" + kInclude + "\n");
}

void write_config(const std::string& data_dir, const std::string& conf) {
    lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(data_dir, kConf)), conf);
    lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(data_dir, "pg_hba.conf")), kHba);
    ensure_include(data_dir);
}

} // namespace

Settings server_settings(int port) {
    if (port < 1 || port > 65535) throw std::runtime_error("the port must come from the catalog (pg-local)");
    Settings settings{
        {"listen_addresses", "'127.0.0.1'"},
        {"port", std::to_string(port)},
        {"password_encryption", "'scram-sha-256'"},
        {"ssl", "off"},
        // No archive, and old segments are removed instead of used again: rewritten data soon leaves the WAL.
        {"archive_mode", "off"},
        {"wal_recycle", "off"},
        {"max_wal_size", "'256MB'"},
        // An open transaction that does nothing would keep VACUUM from removing deleted rows.
        {"idle_in_transaction_session_timeout", "'60s'"},
    };
    settings.insert(settings.end(), log_settings().begin(), log_settings().end());
    return settings;
}

Settings test_settings(int port) {
    Settings settings = server_settings(port);
    for (const auto& [name, value] : Settings{{"cluster_name", "'ludiars-pg-test'"}, {"fsync", "off"}, {"synchronous_commit", "off"}, {"full_page_writes", "off"}}) {
        settings.emplace_back(name, value);
    }
    return settings;
}

std::vector<std::string> initdb_args(const std::string& data_dir, const std::string& password_file, const std::string& superuser) {
    return {"-D", data_dir, "-U", superuser, "--pwfile=" + password_file, "--auth=scram-sha-256", "--encoding=UTF8",
            "--locale-provider=builtin", "--builtin-locale=C.UTF-8", "--locale=C", "--no-instructions"};
}

void write_cluster_config(const std::string& data_dir, int port) {
    const std::string conf = conf_text("src/local-postgres (spec/feature/local-postgres.md). Rewritten on initialize.", server_settings(port));
    try {
        write_config(data_dir, conf);
    } catch (const lapilli::fs::FsError& error) {
        if (std::string(error.what()).ends_with("cannot open")) throw std::runtime_error(kProvisioned);
        throw;
    }
}

void write_test_cluster_config(const std::string& data_dir, int port) {
    write_config(data_dir, conf_text("src/pg-test (spec/feature/test-clusters.md). Rewritten on every start.", test_settings(port)));
}

bool path_exists(const std::string& path) {
    std::error_code error;
    const bool there = stdfs::exists(lapilli::fs::from_utf8(path), error);
    if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted) throw std::runtime_error(kProvisioned);
    return there && !error;
}

bool has_cluster(const std::string& data_dir) { return path_exists(node_path::join(data_dir, "PG_VERSION")); }

void assert_empty_or_missing(const std::string& data_dir) {
    if (path_exists(data_dir) && !stdfs::is_empty(lapilli::fs::from_utf8(data_dir))) {
        throw std::runtime_error("the data folder is not empty and holds no cluster; refusing to initialize over it");
    }
}

} // namespace excubitor::local_postgres
