// Domain: federation
// @spec Revisor の OS 別ビルド依頼
#include "revisor_build/executor.hpp"

#include "backend/catalog_state.hpp"
#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "process/process_log.hpp"
#include "revisor_build/exchange.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <set>

namespace excubitor::revisor_build {
namespace {

using operations::Job;
using operations::Outcome;

/** '.', or folders below the checkout. */
bool is_inner_folder(const std::string& cwd) {
    static const std::regex kFolders("^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$");
    return std::regex_match(cwd, kFolders) && ("/" + cwd + "/").find("/../") == std::string::npos;
}

/** A name a chain can tell a unit by. */
bool is_unit_key(const std::string& name) {
    static const std::regex kKey("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$");
    return std::regex_match(name, kKey);
}

struct TestOutcome {
    std::string name;
    int exit_code = 0;
    long long duration_ms = 0;
};

/** The little a build needs: nothing of Excubitor's own reaches it. */
lapilli::process::EnvList build_environment(const env::Reader& env) {
    lapilli::process::EnvList out;
    for (const char* name : {"PATH", "LANG", "LC_ALL", "TMPDIR", "DEVELOPER_DIR", "SDKROOT"}) {
        if (const auto value = env.get(name)) out.emplace_back(name, *value);
    }
    return out;
}

/** runBuildProcess: adds the test's output to `log`. Throws BuildError when it was not allowed to end. */
TestOutcome run_test(const BuildTest& test, const std::string& inputs, const BuildRequest& request, std::string& log, const Job& job, const ExecutorDeps& deps) {
    const long long started = deps.now_ms();
    const long long remaining = request.expires_at - started;
    if (job.stopping != nullptr && *job.stopping) throw BuildError("build_test_interrupted");
    if (remaining <= 0) throw BuildError("request_expired_before_execution");
    if (!lapilli::process::find_executable(test.command)) throw BuildError("build_test_start_failed");
    lapilli::process::Spec spec;
    // One stream, as it was written: the shell only joins the two and becomes the test itself.
    spec.argv = {"/bin/sh", "-c", "exec \"$0\" \"$@\" 2>&1", test.command};
    spec.argv.insert(spec.argv.end(), test.args.begin(), test.args.end());
    spec.cwd = lapilli::fs::from_utf8(node_path::resolve(inputs, test.cwd));
    spec.env_mode = lapilli::process::EnvMode::replace;
    spec.env = build_environment(*deps.env);
    spec.timeout = std::chrono::milliseconds(std::min(test.timeout_ms, remaining));
    spec.max_stdout = kMaxLogBytes - log.size();
    const auto result = lapilli::process::run(spec, job.stopping);
    if (result.spawn_error) throw BuildError("build_test_start_failed");
    if (result.output_overflow) throw BuildError("build_log_too_large");
    if (result.timed_out) throw BuildError(remaining <= test.timeout_ms ? "request_expired_during_execution" : "build_test_timed_out");
    if (result.cancelled || result.signal != 0) throw BuildError("build_test_interrupted");
    log += result.out;
    return {test.name, result.exit_code, std::max(0LL, deps.now_ms() - started)};
}

void run_tests(const std::string& directory, const BuildRequest& request, const std::string& digest, const SiteConfig& config,
               const std::vector<BuildTest>& tests, const Job& job, const ExecutorDeps& deps) {
    const long long started = deps.now_ms();
    if (started >= request.expires_at) throw BuildError("request_expired_before_execution");
    std::string log;
    Json outcomes = Json::array();
    int exit_code = 0;
    for (const auto& test : tests) {
        job.progress->begin_part("test", is_unit_key(test.name) ? test.name : "");
        TestOutcome outcome;
        try {
            outcome = run_test(test, node_path::join(directory, "inputs"), request, log, job, deps);
        } catch (const BuildError& error) {
            job.progress->end_part(Json{{"name", test.name}}, std::string(error.what()) == "build_test_timed_out" ? "test-timeout" : "not-run");
            throw;
        }
        job.progress->end_part(Json{{"name", test.name}, {"exitCode", outcome.exit_code}}, outcome.exit_code == 0 ? "" : "test-failed");
        if (exit_code == 0) exit_code = outcome.exit_code;
        Json entry = Json::object();
        entry["name"] = outcome.name;
        entry["status"] = outcome.exit_code == 0 ? "passed" : "failed";
        entry["exitCode"] = outcome.exit_code;
        entry["durationMs"] = outcome.duration_ms;
        outcomes.push_back(std::move(entry));
    }
    const long long finished = deps.now_ms();
    if (finished > request.expires_at) throw BuildError("request_expired_during_execution");
    Json result = Json::object();
    result["schema"] = "revisor.cloud-build.result/1";
    result["requestId"] = request.id;
    result["shardId"] = request.shard_id;
    result["headSha"] = request.head_sha;
    result["requestDigest"] = digest;
    result["nonce"] = request.nonce;
    result["environment"] = config.environment;
    result["startedAt"] = process::iso_time(started);
    result["finishedAt"] = process::iso_time(finished);
    result["durationMs"] = finished - started;
    result["status"] = exit_code == 0 ? "passed" : "failed";
    result["exitCode"] = exit_code;
    result["tests"] = std::move(outcomes);
    result["log"] = Json{{"file", "build.log"}, {"size", log.size()}, {"sha256", lapilli::crypto::sha256_hex(log)}};
    write_new_file(node_path::join(directory, "build.log"), log);
    write_new_file(node_path::join(directory, "result.json"), lapilli::json::stringify(result));
}

/** The reasons the asking side may read; anything else is this site's own business. */
bool is_known_reason(const std::string& reason) {
    static const std::set<std::string> kKnown{"request_expired_before_execution", "request_expired_during_execution",   "request_identity_conflict",
                                              "build_environment_mismatch",       "build_test_not_registered_on_site", "build_test_start_failed",
                                              "build_test_interrupted",           "build_test_timed_out",              "build_log_too_large"};
    return kKnown.contains(reason);
}

} // namespace

bool runs_on_mac() {
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
}

std::string machine_arch() {
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x64";
#else
    return "unknown";
#endif
}

std::optional<ExecutorPlace> executor_place(const env::Reader& env, bool is_mac) {
    ExecutorPlace place{env.get("EXCUBITOR_REVISOR_BUILD_SITE_CONFIG").value_or(""), env.get("EXCUBITOR_REVISOR_BUILD_STATE").value_or("")};
    if (!is_mac || place.site_config.empty() || !node_path::is_absolute(place.state)) return std::nullopt;
    return place;
}

SiteConfig read_site_config(const std::string& path) {
    static constexpr double kMostMs = 60.0 * 60'000;
    static const zod::SchemaPtr kSchema = [] {
        const auto test = zod::object({{"name", zod::string({.min = 1})},
                                       {"cwd", zod::string()},
                                       {"command", zod::string()},
                                       {"args", zod::array(zod::string())},
                                       {"timeoutMs", zod::number({.integer = true, .positive = true, .max = kMostMs})}});
        return zod::object({{"environment", zod::unknown()}, {"repositories", zod::record(zod::array(test, 1))}});
    }();
    if (!node_path::is_absolute(path)) throw BuildError("build_site_config_must_be_absolute");
    zod::Context context;
    const auto document = zod::safe_parse(*kSchema, read_build_json(path, 1u << 20), context);
    if (!document) throw BuildShapeError("invalid_build_site_config");
    SiteConfig config;
    config.environment = parse_build_environment((*document)["environment"]);
    for (const auto& repository : (*document)["repositories"].items()) {
        std::vector<BuildTest> tests;
        for (const Json& entry : repository.value()) {
            BuildTest test{entry["name"].get<std::string>(), entry["cwd"].get<std::string>(), entry["command"].get<std::string>(),
                           entry["args"].get<std::vector<std::string>>(), static_cast<long long>(entry["timeoutMs"].get<double>())};
            if (!is_inner_folder(test.cwd) || !node_path::is_absolute(test.command)) throw BuildShapeError("invalid_build_site_config");
            tests.push_back(std::move(test));
        }
        config.repositories.emplace_back(repository.key(), std::move(tests));
    }
    return config;
}

std::vector<BuildTest> select_tests(const SiteConfig& config, const BuildRequest& request, bool is_mac, const std::string& arch) {
    const std::string site_arch = config.environment["arch"].get<std::string>();
    const std::string other_name = arch == "x64" ? "x86_64" : arch == "arm64" ? "aarch64" : arch;
    if (!is_mac || config.environment["os"] != "macos" || (site_arch != arch && site_arch != other_name)) throw BuildError("macos_executor_environment_unavailable");
    if (!environment_fits(request.environment, config.environment)) throw BuildError("build_environment_mismatch");
    if (std::set<std::string>(request.tests.begin(), request.tests.end()).size() != request.tests.size()) throw BuildError("invalid_build_tests");
    const auto known = std::find_if(config.repositories.begin(), config.repositories.end(), [&](const auto& entry) { return entry.first == request.repository; });
    std::vector<BuildTest> out;
    for (const auto& name : request.tests) {
        std::vector<BuildTest> matches;
        if (known != config.repositories.end()) {
            std::copy_if(known->second.begin(), known->second.end(), std::back_inserter(matches), [&](const BuildTest& test) { return test.name == name; });
        }
        if (matches.size() != 1) throw BuildError("build_test_not_registered_on_site");
        out.push_back(std::move(matches.front()));
    }
    return out;
}

Outcome execute_build(const Job& job, const ExecutorDeps& deps) {
    const auto directory = fields::text(job.operation.meta, "build_directory");
    const auto digest = fields::text(job.operation.meta, "build_digest");
    const std::string site_config = deps.env->get("EXCUBITOR_REVISOR_BUILD_SITE_CONFIG").value_or("");
    if (site_config.empty() || !directory || !digest) return Outcome::failed("macos_executor_not_configured");
    Outcome outcome;
    try {
        const Json raw = read_build_json(node_path::join(*directory, "request.json"), kMaxRequestBytes);
        const BuildRequest request = parse_build_request(raw);
        if (operation_id_of(request.id) != job.operation.id || digest_of(raw) != *digest) throw BuildError("request_identity_conflict");
        const SiteConfig config = read_site_config(site_config);
        const auto tests = select_tests(config, request, deps.is_mac, deps.arch);
        job.progress->enter("tests");
        run_tests(*directory, request, *digest, config, tests, job, deps);
    } catch (const std::exception& error) {
        const bool known = is_known_reason(error.what());
        job.progress->step({"tests", false, known ? error.what() : ""});
        if (!known) deps.log(40, "Revisor build execution failed", Json{{"operation_id", job.operation.id}});
        outcome = Outcome::failed(known ? error.what() : "macos_executor_unavailable");
    }
    // The request and the result stay; what was built from does not.
    std::error_code ec;
    std::filesystem::remove_all(lapilli::fs::from_utf8(node_path::join(*directory, "inputs")), ec);
    if (ec) deps.log(40, "failed to remove staged build inputs", Json{{"operation_id", job.operation.id}});
    return outcome;
}

std::string revisor_root(const Json& catalog) {
    const Json* service = backend::find_service(catalog, operations::kBuildService);
    const std::string cwd = service == nullptr || fields::is_true(*service, "disabled") ? "" : fields::text_or_empty(*service, "cwd");
    if (!node_path::is_absolute(cwd)) throw BuildError("revisor_checkout_unavailable");
    return cwd;
}

} // namespace excubitor::revisor_build
