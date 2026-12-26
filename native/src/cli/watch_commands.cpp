// Domain: operator-cli
#include "cli/watch_commands.hpp"

#include "catalog/fragments.hpp"
#include "catalog/loader.hpp"
#include "catalog/root_catalog.hpp"
#include "cli/console.hpp"
#include "common/env.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "daily/daily_scheduler.hpp"
#include "process/exec_capture.hpp"
#include "process/process_log.hpp"
#include "secrets/settings.hpp"
#include "update/ergo_watch/job.hpp"
#include "update/package_audit/audit.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <stdexcept>

namespace excubitor::cli {
namespace {

using lapilli::Json;

constexpr const char* kRuntimeConfig = "excubitor.config.yaml";

const env::Reader& env_now() { return env::process_reader(); }

void quiet(int, const std::string&, const Json&) {}

process::ExecResult exec_now(const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds timeout, bool shell) {
    return process::exec_capture(command, args, cwd, timeout, shell);
}

/** The options one after the other: unlike the other commands, these refuse one they do not know. */
class Reader {
public:
    explicit Reader(const Args& args) : args_(args) {}
    /** Moves on to the next option. */
    bool next() { return ++at_ < args_.size(); }
    [[nodiscard]] bool is(std::string_view name) const { return args_[at_] == name; }
    /** The word behind the option. */
    std::string value() {
        const std::string name = args_[at_];
        if (at_ + 1 >= args_.size() || args_[at_ + 1].empty()) throw std::runtime_error(name + " requires a value");
        return args_[++at_];
    }
    long long positive() {
        const std::string name = args_[at_];
        const double number = lapilli::js_math::js_to_number(value());
        if (!(number > 0) || number != std::floor(number) || number > 9007199254740991.0) throw std::runtime_error(name + " requires a positive integer");
        return static_cast<long long>(number);
    }
    [[noreturn]] void refuse() const { throw std::runtime_error("unknown argument: " + args_[at_]); }

private:
    const Args& args_;
    std::size_t at_ = 0;
};

struct Loaded {
    catalog::FragmentContext context;
    Json catalog;
    Json runtime_config;
};

Loaded load(const std::string& cwd, const std::string& config_path) {
    Loaded loaded;
    loaded.context = catalog::root_fragment_context(env_now(), cwd);
    const std::string path = node_path::resolve(cwd, config_path);
    loaded.catalog = catalog::load_catalog(loaded.context, path).catalog;
    loaded.runtime_config = catalog::read_runtime_config(loaded.context, path);
    return loaded;
}

int ergo_watch_command(const Args& args) {
    const std::string cwd = lapilli::fs::to_utf8(std::filesystem::current_path());
    std::string config_path = kRuntimeConfig;
    bool json = false;
    ergo_watch::JobInput input;
    input.state_dir = node_path::join(node_path::join(cwd, "data"), "ergo-watch");
    for (Reader reader(args); reader.next();) {
        if (reader.is("--deliver") || reader.is("--discord")) input.deliver = true;
        else if (reader.is("--json")) json = true;
        else if (reader.is("--config")) config_path = reader.value();
        else if (reader.is("--state")) input.state_dir = node_path::resolve(cwd, reader.value());
        else reader.refuse();
    }
    const Loaded loaded = load(cwd, config_path);
    input.catalog = loaded.catalog;
    input.config = ergo_watch::parse_config(loaded.runtime_config);
    input.ars_root = loaded.context.ars_root;
    if (input.deliver && input.config["delivery"] == "discord") {
        const auto stored = secrets::Settings(env_now(), quiet).ergo_watch_webhooks();
        if (!stored) throw std::runtime_error("Ergo watch Discord webhook is not configured or enabled");
        input.webhooks = {stored->first, stored->second};
    }
    input.now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    input.run_id = ergo_watch::new_run_id(input.now_ms, lapilli::crypto::random_hex(4));
    input.exec = exec_now;
    input.fetch = lapilli::http::fetch;
    const auto result = ergo_watch::run_job(input);
    if (json) print(result.told);
    else write_to(stdout, result.text + "\n");
    for (const auto& issue : result.told["issues"]) {
        write_to(stderr, "ergo watch: " + fields::text_or_empty(issue, "service") + ": " + fields::text_or_empty(issue, "message") + "\n");
    }
    if (const auto error = fields::text(result.told, "error")) write_to(stderr, "ergo watch: " + *error + "\n");
    return result.ok ? 0 : 1;
}

/** 1 for a problem worth a look, 2 for updates under --fail-on-updates. */
int exit_code_of(const Json& report, bool fail_on_updates) {
    for (const auto& issue : report["issues"]) {
        const std::string code = fields::text_or_empty(issue, "code");
        if (code != "npm_audit_lock_missing" && !code.starts_with("release_notes_")) return 1;
    }
    return fail_on_updates && (!report["updates"].empty() || !report["vulnerabilities"].empty()) ? 2 : 0;
}

int package_audit_command(const Args& args) {
    package_audit::AuditOptions options;
    options.cwd = lapilli::fs::to_utf8(std::filesystem::current_path());
    std::string config_path = lapilli::text::js_trim(env_now().get("EXCUBITOR_PACKAGE_AUDIT_CONFIG").value_or(""));
    if (config_path.empty()) config_path = kRuntimeConfig;
    bool json = false;
    bool discord = false;
    bool fail_on_updates = false;
    for (Reader reader(args); reader.next();) {
        if (reader.is("--json")) json = true;
        // --deliver is what `npm run packages:audit:daily` says.
        else if (reader.is("--discord") || reader.is("--deliver")) discord = true;
        else if (reader.is("--fail-on-updates")) fail_on_updates = true;
        else if (reader.is("--no-release-notes")) options.release_notes = false;
        else if (reader.is("--local-only")) options.global = false;
        else if (reader.is("--global-only")) options.local = false;
        else if (reader.is("--config")) config_path = reader.value();
        else if (reader.is("--timeout-ms")) options.timeout = std::chrono::milliseconds(reader.positive());
        else if (reader.is("--concurrency")) options.concurrency = static_cast<std::size_t>(reader.positive());
        else reader.refuse();
    }
    if (!options.local && !options.global) throw std::runtime_error("--local-only and --global-only cannot be used together");
    const Loaded loaded = load(options.cwd, config_path);
    options.catalog = loaded.catalog;
    options.config = package_audit::parse_config(loaded.runtime_config);
    options.captured_at = process::iso_now();
    options.exec = exec_now;
    options.fetch = lapilli::http::fetch;
    const Json report = package_audit::audit_packages(options);
    if (discord) {
        const auto webhook = secrets::Settings(env_now(), quiet).package_audit_webhook();
        if (!webhook) throw std::runtime_error("package audit Discord webhook is not configured or enabled");
        for (const auto& message : package_audit::format_discord(report)) daily::send_discord_webhook(*webhook, message, options.fetch);
    }
    if (json) print(report);
    else write_to(stdout, package_audit::format_text(report) + "\n");
    return exit_code_of(report, fail_on_updates);
}

} // namespace

std::optional<int> run_watch_command(const std::vector<std::string>& args) {
    const std::string name = args.empty() ? "" : args[0];
    if (name != "ergo-watch" && name != "package-audit") return std::nullopt;
    try {
        return name == "ergo-watch" ? ergo_watch_command(args) : package_audit_command(args);
    } catch (const std::exception& error) {
        write_to(stderr, (name == "ergo-watch" ? "ergo watch failed: " : "package audit failed: ") + std::string(error.what()) + "\n");
        return 1;
    }
}

} // namespace excubitor::cli
