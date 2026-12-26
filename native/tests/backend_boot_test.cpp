// Domain: http-api
// Stage 5a-3: what excubitor-backend.exe knows about itself. The boot modes, the build and runtime
// version, and /health (every field its own; the Node child only decides readiness).
#include "lapilli/test/check.hpp"

#include "backend/boot_mode.hpp"
#include "backend/build_version.hpp"
#include "backend/health_cache.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace be = excubitor::backend;
using excubitor::test::FakeEnv;
using lapilli::Json;

namespace {

/** A git that answers the two commands the version needs. */
be::GitRunner fake_git(std::optional<std::string> count, std::optional<std::string> hash, int* calls = nullptr) {
    return [=](const std::vector<std::string>& args, const std::string&) -> std::optional<std::string> {
        if (calls != nullptr) ++*calls;
        return args.at(0) == "rev-list" ? count : hash;
    };
}

const Json kCatalog = {{"project_versions", {{"excubitor", {{"major", 1}, {"minor", 4}}}}}};

} // namespace

LAPILLI_TEST("boot mode: safe mode from env or --safe, never in service mode; log safe mode apart") {
    const auto none = be::detect_boot_mode(FakeEnv(), {});
    LAPILLI_CHECK(!none.service && !none.safe && !none.log_safe);
    LAPILLI_CHECK(be::detect_boot_mode(FakeEnv({{"EXCUBITOR_SAFE_MODE", "1"}}), {}).safe);
    LAPILLI_CHECK(!be::detect_boot_mode(FakeEnv({{"EXCUBITOR_SAFE_MODE", "true"}}), {}).safe);
    LAPILLI_CHECK(be::detect_boot_mode(FakeEnv(), {"--safe"}).safe);
    const auto by_flag = be::detect_boot_mode(FakeEnv({{"EXCUBITOR_SAFE_MODE", "1"}}), {"--safe", "--service"});
    LAPILLI_CHECK(by_flag.service && !by_flag.safe);
    const auto by_env = be::detect_boot_mode(FakeEnv({{"EXCUBITOR_SERVICE_MODE", "1"}}), {"--safe", "--no-logs"});
    LAPILLI_CHECK(by_env.service && !by_env.safe && by_env.log_safe);
    LAPILLI_CHECK(be::detect_boot_mode(FakeEnv({{"EXCUBITOR_LOG_SAFE_MODE", "1"}}), {}).log_safe);
}

LAPILLI_TEST("build version: catalog major.minor with the commit count, the env build number first, 0 without git") {
    const Json git = be::resolve_build_version(kCatalog, "excubitor", "/x", FakeEnv(), fake_git("812", "0123456789ab"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(git),
                     std::string(R"({"project_code":"excubitor","major":1,"minor":4,"patch":812,"version":"1.4.812",)"
                                 R"("patch_source":"git","git_hash":"0123456789ab"})"));
    LAPILLI_CHECK_EQ(be::runtime_version_of(git), std::string("1.4.812"));

    int calls = 0;
    const Json by_env = be::resolve_build_version(
        kCatalog, "excubitor", "/x", FakeEnv({{"EXCUBITOR_BUILD_NUMBER", "-1"}, {"BUILD_NUMBER", " 77 "}}), fake_git("812", "h", &calls));
    LAPILLI_CHECK_EQ(by_env["version"], Json("1.4.77"));
    LAPILLI_CHECK_EQ(by_env["patch_source"], Json("env"));
    LAPILLI_CHECK_EQ(calls, 1);  // only the hash

    const Json fallback = be::resolve_build_version(kCatalog, "excubitor", "/x", FakeEnv(), fake_git(std::nullopt, std::nullopt));
    LAPILLI_CHECK_EQ(fallback["version"], Json("1.4.0"));
    LAPILLI_CHECK_EQ(fallback["patch_source"], Json("fallback"));
    LAPILLI_CHECK(fallback["git_hash"].is_null());
}

LAPILLI_TEST("build version: null for a project the catalog does not name, published as 0.0.0+unversioned") {
    LAPILLI_CHECK(be::resolve_build_version(Json::object(), "excubitor", "/x", FakeEnv(), fake_git("1", "h")).is_null());
    LAPILLI_CHECK(be::resolve_build_version(kCatalog, "other", "/x", FakeEnv(), fake_git("1", "h")).is_null());
    LAPILLI_CHECK_EQ(be::runtime_version_of(nullptr), std::string("0.0.0+unversioned"));
}

LAPILLI_TEST("health: 503 until Node answers, then 200 with this process's own fields; 503 after three failed polls") {
    int tick = 0;
    be::BootMode mode;
    mode.log_safe = true;
    be::HealthCache cache({42, std::string("tok"), mode, "2026-12-24T00:00:00.000Z"},
                          [&tick] { return "2026-12-24T00:00:0" + std::to_string(++tick) + ".000Z"; });
    auto answer = cache.answer();
    LAPILLI_CHECK_EQ(answer.status, 503);
    LAPILLI_CHECK_EQ(answer.body,
                     std::string(R"({"ok":false,"service":"excubitor","version":"unknown","pid":42,"instance_token":"tok",)"
                                 R"("safe_mode":false,"log_safe_mode":true,"started_at":"2026-12-24T00:00:00.000Z","node_pid":null,)"
                                 R"("node_ready":false,"node_checked_at":null,"monitor_checked_at":null,"error":"node_backend_not_ready"})"));
    LAPILLI_CHECK_EQ(cache.liveness().status, 503);
    LAPILLI_CHECK_EQ(cache.liveness().body, std::string(R"({"ok":false,"service":"excubitor","version":"unknown"})"));
    cache.set_version("1.4.812");
    cache.record(true, 7);
    cache.set_monitor_checked_at("T");
    LAPILLI_CHECK_EQ(cache.liveness().status, 200);
    LAPILLI_CHECK_EQ(cache.liveness().body, std::string(R"({"ok":true,"service":"excubitor","version":"1.4.812"})"));
    answer = cache.answer();
    LAPILLI_CHECK_EQ(answer.status, 200);
    LAPILLI_CHECK_EQ(answer.body,
                     std::string(R"({"ok":true,"service":"excubitor","version":"1.4.812","pid":42,"instance_token":"tok",)"
                                 R"("safe_mode":false,"log_safe_mode":true,"started_at":"2026-12-24T00:00:00.000Z","node_pid":7,)"
                                 R"("node_ready":true,"node_checked_at":"2026-12-24T00:00:01.000Z","monitor_checked_at":"T"})"));
    cache.record(false, 7);
    cache.record(false, 7);
    LAPILLI_CHECK_EQ(cache.answer().status, 200);
    LAPILLI_CHECK_EQ(lapilli::json::parse(cache.answer().body)["node_checked_at"], Json("2026-12-24T00:00:03.000Z"));
    cache.record(false, 7);
    LAPILLI_CHECK_EQ(cache.answer().status, 503);
    cache.record(true, 7);
    cache.set_monitor_checked_at("T");
    LAPILLI_CHECK_EQ(cache.answer().status, 200);
}

LAPILLI_TEST("health: no token is null; a version with control characters is not claimed") {
    be::HealthCache cache({1, std::nullopt, {}, "t"}, [] { return std::string("t"); });
    cache.set_version("1.0\n2");
    const Json body = lapilli::json::parse(cache.answer().body);
    LAPILLI_CHECK(body["instance_token"].is_null());
    LAPILLI_CHECK_EQ(body["version"], Json("unknown"));
}

LAPILLI_TEST("health: a supervisor that compares digests is told no token") {
    const be::HealthCache cache({1, std::string("tok"), {}, "t", true}, [] { return std::string("t"); });
    const Json body = lapilli::json::parse(cache.answer().body);
    LAPILLI_CHECK(body["instance_token"].is_null());
    LAPILLI_CHECK_EQ(body["instance_sha256"], Json(lapilli::crypto::sha256_hex("tok")));
}
