// Domain: operator-cli
// ex-native: the shared C++ parts behind one command line (stage 2 of the native migration).
//   ex-native version              OpenSSL, SQLite and yaml-cpp versions (each used once)
//   ex-native dump catalog         {fragment_files, catalog} as scripts/native/dump.ts writes it
//   ex-native dump env [code...]   each service's child env: names and value sha256, never values
//   ex-native debug yaml <file>    the file as js-yaml's load() returns it (JSON)
//   ex-native debug listeners      TCP listeners as listListeners() returns them (JSON)
//   ex-native debug identity <pid...>  each pid's creation time as readProcessIdentity() reads it
//   ex-native debug describe <pid...>  each pid's name and command line (reconcile.ts describeProcess)
//   ex-native debug schema <file>  applies db/excubitor_schema to the SQLite file (created when missing)
//   ex-native mcp                  the MCP server over stdio (`npm run mcp`); its tools ask the backend on EXCUBITOR_PORT
//   ex-native local-postgres | garnet-app | test-clusters | pg-backup ...   the operator's commands (`npm run local-postgres` and so on)
//   ex-native service <code>       what the catalog entries pg-local, garnet-app, garnet-test, pg-test and pg-backup run
//   ex-native agent-token | mesh-legacy-monitor | release ...   the administrator's commands (`npm run agent-token` and so on)
//   ex-native ergo-watch | package-audit ...   what a scheduled task runs (`npm run ergo:watch` and `npm run packages:audit`)
//   ex-native breakaway-launch     the short-lived launcher WMI starts outside the supervisor's job
//                                  (process/breakaway.hpp; its spec comes from the environment)
// Run from the Excubitor checkout whose data you want, as for the service. Output is JSON on
// stdout ("\n" line ends); warnings go to stderr.
#include "catalog/yaml_js.hpp"
#include "cli/admin_commands.hpp"
#include "cli/cluster_commands.hpp"
#include "cli/watch_commands.hpp"
#include "common/env.hpp"
#include "common/number_text.hpp"
#include "db/excubitor_schema.hpp"
#include "db/sqlite.hpp"
#include "dump/dump.hpp"
#include "mcp/tools.hpp"
#include "process/breakaway.hpp"
#include "process/describe.hpp"
#include "process/identity.hpp"
#include "process/listeners.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <openssl/crypto.h>
#include <sqlite3.h>
#include <yaml-cpp/yaml.h>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

std::string sqlite_probe() {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_MEMORY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return "open failed";
    }
    sqlite3_stmt* statement = nullptr;
    std::string value = "query failed";
    if (sqlite3_prepare_v2(db, "select sqlite_version()", -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): SQLite returns UTF-8 as unsigned char* (§C2.5)
        value = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

std::string yaml_probe() {
    const YAML::Node node = YAML::Load("probe: {ok: true}");
    return node["probe"]["ok"].as<bool>() ? "ok" : "unexpected";
}

void write_out(const std::string& text) { std::fwrite(text.data(), 1, text.size(), stdout); }

void write_warnings(const std::vector<std::string>& warnings) {
    for (const std::string& warning : warnings) {
        const std::string line = "warning: " + warning + "\n";
        std::fwrite(line.data(), 1, line.size(), stderr);
    }
}

int usage() {
    std::fputs("Usage: ex-native version\n"
                "       ex-native dump catalog\n"
                "       ex-native dump env [code...]\n"
                "       ex-native debug yaml <file>\n"
                "       ex-native debug listeners\n"
                "       ex-native debug identity <pid...>\n"
                "       ex-native debug describe <pid...>\n"
                "       ex-native mcp\n"
                "       ex-native local-postgres install|initialize|provision|roles|status|service\n"
                "       ex-native garnet-app install|users|status\n"
                "       ex-native test-clusters credentials|status\n"
                "       ex-native pg-backup key|status|prune|drill|restore|step|publish|discard\n"
                "       ex-native service pg-local|garnet-app|garnet-test|pg-test|pg-backup\n"
                "       ex-native agent-token mesh|rotate-mesh|service <code>\n"
                "       ex-native mesh-legacy-monitor status|enable --reason <text>|disable\n"
                "       ex-native release <name|path.yaml> [--version <v>] [--dry-run] [--skip-build] [--skip-install] [--skip-archive]\n"
                "       ex-native ergo-watch [--deliver] [--json] [--config <path>] [--state <dir>]\n"
                "       ex-native package-audit [--json] [--discord] [--fail-on-updates] [--no-release-notes] [--local-only|--global-only]\n"
                "                               [--config <path>] [--timeout-ms <n>] [--concurrency <n>]\n",
                stderr);
    return 2;
}

int version() {
    lapilli::Json report = lapilli::Json::object();
    report["ex_native"] = "0.2.0";
    report["openssl"] = OpenSSL_version(OPENSSL_VERSION);
    report["sqlite"] = sqlite_probe();
    report["yaml_cpp"] = yaml_probe();
    write_out(lapilli::json::stringify(report) + "\n");
    return 0;
}

int dump(const std::vector<std::string>& args) {
    excubitor::dump::DumpContext context;
    context.cwd = lapilli::fs::to_utf8(std::filesystem::current_path());
    lapilli::Json document;
    if (args[0] == "catalog" && args.size() == 1) {
        document = excubitor::dump::dump_catalog(context);
    } else if (args[0] == "env") {
        document = excubitor::dump::dump_env(context, std::vector<std::string>(args.begin() + 1, args.end()));
    } else {
        return usage();
    }
    write_warnings(context.warnings);
    write_out(lapilli::json::stringify(document, 2) + "\n");
    return 0;
}

int debug_yaml(const std::string& file) {
    const std::string text = lapilli::text::sanitize_utf8(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(file), 64u << 20));
    const auto value = excubitor::catalog::load_yaml(text);
    write_out(value ? lapilli::json::stringify(*value) + "\n" : "undefined\n");
    return 0;
}

int debug_listeners() {
    lapilli::Json out = lapilli::Json::array();
    for (const auto& listener : excubitor::process::list_listeners()) {
        lapilli::Json item = lapilli::Json::object();
        item["port"] = listener.port;
        item["pids"] = lapilli::Json::array();
        for (long long pid : listener.pids) item["pids"].push_back(pid);
        item["processNames"] = lapilli::Json::array();
        for (const auto& name : listener.process_names) item["processNames"].push_back(name);
        item["bindings"] = lapilli::Json::array();
        for (const auto& binding : listener.bindings) {
            lapilli::Json entry = lapilli::Json::object();
            entry["address"] = binding.address;
            entry["pid"] = binding.pid;
            if (binding.process_name) entry["processName"] = *binding.process_name;
            item["bindings"].push_back(entry);
        }
        out.push_back(item);
    }
    write_out(lapilli::json::stringify(out, 2) + "\n");
    return 0;
}

int debug_identity(const std::vector<std::string>& pids) {
    lapilli::Json out = lapilli::Json::object();
    for (const std::string& text : pids) {
        const auto identity = excubitor::process::read_identity(excubitor::require_integer<long long>(text));
        out[text] = identity ? lapilli::Json(identity->started_at) : lapilli::Json(nullptr);
    }
    write_out(lapilli::json::stringify(out, 2) + "\n");
    return 0;
}

int debug_describe(const std::vector<std::string>& pids) {
    lapilli::Json out = lapilli::Json::object();
    for (const std::string& text : pids) {
        const auto description = excubitor::process::describe_process(excubitor::require_integer<long long>(text));
        if (!description) {
            out[text] = nullptr;
            continue;
        }
        lapilli::Json entry = lapilli::Json::object();
        entry["name"] = description->name.value_or("");
        entry["commandLine"] = description->command_line.value_or("");
        out[text] = entry;
    }
    write_out(lapilli::json::stringify(out, 2) + "\n");
    return 0;
}

int debug_schema(const std::string& file) {
    excubitor::db::Database database(file, true);
    excubitor::db::ensure_excubitor_schema(database);
    return 0;
}

int serve_mcp() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    excubitor::mcp::ToolOptions options;
    options.base_url = "http://127.0.0.1:" + excubitor::env::get("EXCUBITOR_PORT").value_or("17332");
    const excubitor::mcp::Tools tools(std::move(options));
    const auto read_line = []() -> std::optional<std::string> {
        std::string line;
        if (!std::getline(std::cin, line)) return std::nullopt;
        return line;
    };
    excubitor::mcp::serve_lines(tools, read_line, [](const std::string& line) {
        write_out(line);
        std::fflush(stdout);
    });
    return 0;
}

int run(const std::vector<std::string>& args) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    if (args.size() == 1 && args[0] == excubitor::process::kBreakawayLaunchCommand) {
        return excubitor::process::run_breakaway_launcher();
    }
    if (args.size() == 1 && args[0] == "version") return version();
    if (args.size() == 1 && args[0] == "mcp") return serve_mcp();
    if (args.size() == 2 && args[0] == "service") return excubitor::cli::run_cluster_service(args[1]);
    if (const auto code = excubitor::cli::run_cluster_command(args)) return *code;
    if (const auto code = excubitor::cli::run_admin_command(args)) return *code;
    if (const auto code = excubitor::cli::run_watch_command(args)) return *code;
    if (args.size() >= 2 && args[0] == "dump") return dump(std::vector<std::string>(args.begin() + 1, args.end()));
    if (args.size() == 3 && args[0] == "debug" && args[1] == "yaml") return debug_yaml(args[2]);
    if (args.size() == 2 && args[0] == "debug" && args[1] == "listeners") return debug_listeners();
    if (args.size() == 3 && args[0] == "debug" && args[1] == "schema") return debug_schema(args[2]);
    if (args.size() >= 3 && args[0] == "debug" && args[1] == "identity") {
        return debug_identity(std::vector<std::string>(args.begin() + 2, args.end()));
    }
    if (args.size() >= 3 && args[0] == "debug" && args[1] == "describe") {
        return debug_describe(std::vector<std::string>(args.begin() + 2, args.end()));
    }
    return usage();
}

int run_guarded(const std::vector<std::string>& args) {
    try {
        return run(args);
    } catch (const std::exception& error) {
        const std::string line = std::string("ex-native: ") + error.what() + "\n";
        std::fwrite(line.data(), 1, line.size(), stderr);
        return 1;
    }
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(excubitor::env::narrow(argv[i]));
    return run_guarded(args);
}
#else
int main(int argc, char** argv) { return run_guarded(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
