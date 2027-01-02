// Domain: local-control
// Stage 3c-3: the docker-compose runtime (the commands, the version override and its redaction,
// the bounded outputs), the Android runtime (the config check, the repository and APK rules, the
// adb sequence) and claude-port-fix (the prompt, the directory, the CLI's result). Every child
// process is a fake runner; nothing here starts docker, adb or claude.
#include "lapilli/test/check.hpp"

#include "supervisor/android_control.hpp"
#include "supervisor/compose_control.hpp"
#include "supervisor/emergency.hpp"
#include "supervisor/service_executor.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace sv = excubitor::supervisor;
using excubitor::test::TempDir;
using lapilli::Json;
using lapilli::process::Result;
using lapilli::process::Spec;

namespace {

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

Result exited(int code, std::string out = "", std::string err = "") {
    Result result;
    result.exit_code = code;
    result.out = std::move(out);
    result.err = std::move(err);
    return result;
}

std::string joined(const std::vector<std::string>& argv) {
    std::string out;
    for (const std::string& arg : argv) out += (out.empty() ? "" : " ") + arg;
    return out;
}

Json compose_service(const TempDir& dir) {
    Json service = lapilli::json::parse(R"({"code":"stack","runtime":"docker-compose","services":["api"]})");
    service["compose_file"] = dir.file("compose.yaml");
    return service;
}

} // namespace

LAPILLI_TEST("compose: stop runs docker compose stop with the env and no override") {
    TempDir dir;
    std::vector<Spec> seen;
    sv::ComposeDeps deps;
    deps.run = [&](const Spec& spec) {
        seen.push_back(spec);
        return exited(0, "  stopped\n");
    };
    const auto result = sv::control_docker_compose(compose_service(dir), "stop", {{"A", "1"}}, deps);
    LAPILLI_CHECK(result.ok);
    LAPILLI_CHECK_EQ(result.stdout_text, std::string("stopped"));
    LAPILLI_CHECK_EQ(result.command, "docker compose -f " + dir.file("compose.yaml") + " stop api");
    LAPILLI_CHECK_EQ(joined(seen.at(0).argv), result.command);
    LAPILLI_CHECK(seen[0].env == excubitor::process::EnvList({{"A", "1"}}));
    LAPILLI_CHECK_EQ(seen[0].timeout.count(), 30000LL);
}

LAPILLI_TEST("compose: start and restart add the version override, shown and redacted as a label") {
    TempDir dir;
    dir.write("compose.yaml", "services:\n  api:\n    image: x\n  worker:\n    image: y\n");
    TempDir temp;
    std::string override_text;
    std::filesystem::path override_path;
    std::vector<Spec> seen;
    sv::ComposeDeps deps;
    deps.temp_root = [&] { return lapilli::fs::from_utf8(temp.str()); };
    deps.run = [&](const Spec& spec) {
        seen.push_back(spec);
        override_path = lapilli::fs::from_utf8(spec.argv.at(5));
        override_text = lapilli::fs::read_file_or_throw(override_path, 1u << 20);
        const std::string path = spec.argv.at(5);
        return exited(1, "using " + path, "error in " + path);
    };
    const excubitor::process::EnvList env{{"EXCUBITOR_SERVICE_VERSION", "1.2.3"}};
    const auto start = sv::control_docker_compose(compose_service(dir), "start", env, deps);
    LAPILLI_CHECK(!start.ok);
    LAPILLI_CHECK_EQ(start.exit_code, 1LL);
    LAPILLI_CHECK_EQ(start.command, "docker compose -f " + dir.file("compose.yaml") + " -f <runtime-version-override> up -d api");
    LAPILLI_CHECK_EQ(start.stdout_text, std::string("using <runtime-version-override>"));
    LAPILLI_CHECK_EQ(start.stderr_text, std::string("error in <runtime-version-override>"));
    LAPILLI_CHECK_EQ(override_text, std::string("services:\n  \"api\":\n    environment:\n      EXCUBITOR_SERVICE_VERSION: \"1.2.3\"\n"
                                                "      VITE_EXCUBITOR_SERVICE_VERSION: \"1.2.3\"\n  \"worker\":\n    environment:\n"
                                                "      EXCUBITOR_SERVICE_VERSION: \"1.2.3\"\n      VITE_EXCUBITOR_SERVICE_VERSION: \"1.2.3\"\n"));
    std::error_code error;
    LAPILLI_CHECK(!std::filesystem::exists(override_path.parent_path(), error)); // removed after the run

    const auto restart = sv::control_docker_compose(compose_service(dir), "restart", env, deps);
    LAPILLI_CHECK_EQ(restart.command,
                     "docker compose -f " + dir.file("compose.yaml") + " -f <runtime-version-override> up -d --force-recreate --no-deps api");
}

LAPILLI_TEST("compose: refusals, the timeout and the bounded outputs") {
    TempDir dir;
    sv::ComposeDeps deps;
    deps.run = [](const Spec&) { return exited(0); };
    Json service = compose_service(dir);
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "start", {}, deps); }),
                     std::string("service stack is missing EXCUBITOR_SERVICE_VERSION"));
    const excubitor::process::EnvList env{{"EXCUBITOR_SERVICE_VERSION", "1"}};
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "start", env, deps); }),
                     std::string("service stack compose file could not be read for runtime version injection"));
    dir.write("compose.yaml", "services: [a\n  password: secret");
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "start", env, deps); }),
                     std::string("service stack compose file is invalid YAML for runtime version injection"));
    dir.write("compose.yaml", "version: '3'\n");
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "start", env, deps); }),
                     std::string("service stack compose file has no services mapping"));
    dir.write("compose.yaml", "services: {}\n");
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "start", env, deps); }),
                     std::string("service stack compose file declares no services for EXCUBITOR_SERVICE_VERSION injection"));
    service["compose_file"] = nullptr;
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "stop", {}, deps); }),
                     std::string("service stack has no compose_file"));
    service["runtime"] = "node";
    LAPILLI_CHECK_EQ(throws_message([&] { sv::control_docker_compose(service, "stop", {}, deps); }),
                     std::string("controlDockerCompose called for runtime=node"));

    deps.run = [](const Spec&) {
        Result result = exited(-1, "", "partial");
        result.timed_out = true;
        return result;
    };
    const auto timed_out = sv::control_docker_compose(compose_service(dir), "stop", {}, deps);
    LAPILLI_CHECK(!timed_out.ok);
    LAPILLI_CHECK_EQ(timed_out.exit_code, -1LL);
    LAPILLI_CHECK_EQ(timed_out.stderr_text, std::string("partial\n[timeout after 30000ms]"));

    deps.run = [](const Spec&) {
        Result result;
        result.spawn_error = lapilli::process::SpawnError{lapilli::process::SpawnErrorKind::not_found, "ENOENT", "not found"};
        return result;
    };
    LAPILLI_CHECK_EQ(sv::control_docker_compose(compose_service(dir), "stop", {}, deps).stderr_text, std::string("spawn docker ENOENT"));

    LAPILLI_CHECK_EQ(sv::captured_docker_text(" x \n", true), std::string("[output truncated]\nx"));
    deps.run = [](const Spec&) { return exited(0, std::string(70 * 1024, 'a') + "end"); };
    const auto long_output = sv::control_docker_compose(compose_service(dir), "stop", {}, deps);
    LAPILLI_CHECK_EQ(long_output.stdout_text.size(), std::string("[output truncated]\n").size() + sv::kDockerOutputLimitBytes);
    LAPILLI_CHECK(long_output.stdout_text.rfind("[output truncated]\naaa", 0) == 0);
}

namespace {

/** A repository with .git, a fake adb.exe and app.apk; the adb answers come from `answer`. */
struct AndroidFixture {
    TempDir repo;
    TempDir tools;
    std::vector<std::string> calls;
    std::function<Result(const std::vector<std::string>& args)> answer;

    AndroidFixture() {
        std::filesystem::create_directories(lapilli::fs::from_utf8(repo.file(".git")));
        repo.write("out/app.apk", "apk");
        tools.write("adb.exe", "");
    }

    Json service(const std::string& apk = "out/app.apk") const {
        Json android = Json::object();
        android["adb"] = tools.file("adb.exe");
        android["serial"] = "emulator-5554";
        android["apk"] = apk;
        android["package"] = "com.example.app";
        android["activity"] = ".MainActivity";
        Json out = Json::object();
        out["code"] = "phone";
        out["runtime"] = "android";
        out["cwd"] = repo.str();
        out["android"] = android;
        return out;
    }

    sv::AndroidDeps deps() {
        sv::AndroidDeps out;
        out.run = [this](const Spec& spec) {
            const std::vector<std::string> args(spec.argv.begin() + 3, spec.argv.end());
            calls.push_back(joined(args));
            if (args == std::vector<std::string>{"get-state"}) return exited(0, "device\n");
            return answer(args);
        };
        return out;
    }
};

} // namespace

LAPILLI_TEST("android: the config is strict and checked field by field") {
    const Json good = lapilli::json::parse(
        R"({"adb":"C:/a/adb.exe","serial":"emulator-5554","apk":"a.apk","package":"com.example.app","activity":".Main"})");
    LAPILLI_CHECK_EQ(sv::parse_android_app(good).package, std::string("com.example.app"));
    const auto bad = [&](const std::string& key, const Json& value) {
        Json copy = good;
        copy[key] = value;
        return throws_message([&] { sv::parse_android_app(copy); });
    };
    LAPILLI_CHECK_EQ(bad("serial", "has space"), std::string("Invalid android config: serial"));
    LAPILLI_CHECK_EQ(bad("serial", std::string(129, 'a')), std::string("Invalid android config: serial"));
    LAPILLI_CHECK_EQ(bad("package", "single"), std::string("Invalid android config: package"));
    LAPILLI_CHECK_EQ(bad("activity", "1Main"), std::string("Invalid android config: activity"));
    LAPILLI_CHECK_EQ(bad("adb", ""), std::string("Invalid android config: adb"));
    LAPILLI_CHECK_EQ(bad("extra", 1), std::string("Invalid android config: unrecognized key extra"));
}

LAPILLI_TEST("android: start installs and launches, stop force-stops, status asks pidof") {
    AndroidFixture fixture;
    bool running = false;
    fixture.answer = [&](const std::vector<std::string>& args) {
        if (args.at(0) == "install") return exited(0, "Performing Streamed Install\nSuccess\n");
        if (args.at(1) == "am" && args.at(2) == "start") {
            running = true;
            return exited(0, "Starting: Intent\nStatus: ok\nLaunchState: COLD\n");
        }
        if (args.at(1) == "am" && args.at(2) == "force-stop") {
            running = false;
            return exited(0);
        }
        if (args.at(1) == "pidof") return running ? exited(0, "1234\n") : exited(1);
        return exited(9, "", "unexpected");
    };
    const auto start = sv::control_android(fixture.service(), "start", fixture.deps());
    LAPILLI_CHECK(start.ok);
    LAPILLI_CHECK_EQ(start.stdout_text, std::string("running"));
    LAPILLI_CHECK_EQ(start.command, std::string("android start phone"));
    LAPILLI_CHECK(fixture.calls.at(1).rfind("install -r ", 0) == 0);
    LAPILLI_CHECK_EQ(fixture.calls.at(2), std::string("shell am start -W -n com.example.app/.MainActivity"));

    const Json status = sv::android_status(fixture.service(), fixture.deps());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(status),
                     std::string(R"({"kind":"service-status","code":"phone","runtime":"android","state":"running","running":true,"pid":null})"));

    const auto stop = sv::control_android(fixture.service(), "stop", fixture.deps());
    LAPILLI_CHECK(stop.ok);
    LAPILLI_CHECK_EQ(stop.stdout_text, std::string("stopped"));
}

LAPILLI_TEST("android: refusals come back as failed results") {
    AndroidFixture fixture;
    fixture.answer = [](const std::vector<std::string>& args) {
        if (args.at(0) == "install") return exited(0, "Failure [INSTALL_FAILED]\n");
        return exited(0);
    };
    const auto message = [&](const Json& service, const std::string& action = "start") {
        const auto result = sv::control_android(service, action, fixture.deps());
        LAPILLI_CHECK(!result.ok);
        LAPILLI_CHECK_EQ(result.exit_code, -1LL);
        return result.stderr_text;
    };
    LAPILLI_CHECK_EQ(message(fixture.service()), std::string("ADB did not confirm APK installation"));
    LAPILLI_CHECK_EQ(message(fixture.service("../outside.apk")).find("realpath") != std::string::npos ||
                         message(fixture.service("../outside.apk")) == "APK must be a file inside the owning repository",
                     true);
    fixture.repo.write("notes.txt", "x");
    LAPILLI_CHECK_EQ(message(fixture.service("notes.txt")), std::string("APK must be a file inside the owning repository"));

    Json relative = fixture.service();
    relative["cwd"] = "relative/path";
    LAPILLI_CHECK_EQ(message(relative), std::string("Android service requires absolute cwd and adb paths"));

    TempDir worktree;
    worktree.write(".git", "gitdir: elsewhere");
    Json linked = fixture.service();
    linked["cwd"] = worktree.str();
    LAPILLI_CHECK_EQ(message(linked), std::string("Android launch requires repository body, not a worktree"));

    fixture.tools.write("tool.exe", "");
    Json not_adb = fixture.service();
    not_adb["android"]["adb"] = fixture.tools.file("tool.exe");
    LAPILLI_CHECK_EQ(message(not_adb), std::string("Configured adb is not an ADB executable"));

    sv::AndroidDeps offline;
    offline.run = [](const Spec&) { return exited(0, "offline\n"); };
    LAPILLI_CHECK_EQ(sv::control_android(fixture.service(), "stop", offline).stderr_text,
                     std::string("Selected Android device is unavailable or unauthorized"));

    fixture.answer = [](const std::vector<std::string>& args) {
        if (args.at(1) == "pidof") return exited(1, "", "pidof: error");
        return exited(0);
    };
    LAPILLI_CHECK_EQ(throws_message([&] { sv::android_status(fixture.service(), fixture.deps()); }), std::string("pidof: error"));
}

LAPILLI_TEST("claude-port-fix: the prompt lists the project's services and the operator note") {
    const Json catalog = lapilli::json::parse(R"({"services":[
        {"code":"cernere","name":"Cernere","runtime":"node","port":3000,"project_code":"cernere","component":"backend"},
        {"code":"cernere-worker","name":"Worker","runtime":"python","project_code":"cernere"},
        {"code":"other","name":"Other","runtime":"node","port":4000}]})");
    const Json& service = catalog.at("services").at(0);
    const std::string prompt = sv::build_port_fix_prompt(catalog, service, std::string("check vite"));
    LAPILLI_CHECK_EQ(prompt,
                     std::string("You are an operations assistant invoked by Excubitor for a local emergency workaround.\n"
                                 "Goal: unblock local development by stopping only the process that is incorrectly occupying the target "
                                 "service port.\n\nTarget service: cernere (Cernere)\nTarget project: cernere\nTarget component: backend\n"
                                 "Target port: 3000\n\nProject services:\nbackend cernere port=3000 runtime=node\n"
                                 "service cernere-worker port=- runtime=python\n\nRules:\n- You may inspect local processes and ports.\n"
                                 "- You may kill only processes that are listening on the target port or clearly belong to the target "
                                 "service.\n- Do not edit files, run git commands, install packages, or kill unrelated infrastructure "
                                 "processes.\n- Print the commands you ran and the final result.\n\nOperator note:\ncheck vite"));
    const std::string plain = sv::build_port_fix_prompt(catalog, catalog.at("services").at(2), std::nullopt);
    LAPILLI_CHECK(plain.find("Project services:\nservice other port=4000 runtime=node\n") != std::string::npos);
    LAPILLI_CHECK(plain.find("Target component: -") != std::string::npos);
    LAPILLI_CHECK_EQ(plain.substr(plain.size() - 3), std::string("t.\n")); // the empty note still adds the last newline
}

LAPILLI_TEST("claude-port-fix: runs claude -p in the service's directory with the prompt on stdin") {
    const Json catalog = lapilli::json::parse(R"({"services":[{"code":"stack","name":"Stack","runtime":"docker-compose",
        "compose_file":"C:/repo/stack/compose.yaml","port":8080}]})");
    std::vector<Spec> seen;
    sv::ClaudeCliDeps deps;
    deps.cli = "claude.exe";
    deps.bash_path = "C:/Git/bin/bash.exe";
    deps.run = [&](const Spec& spec) {
        seen.push_back(spec);
        return exited(0, "killed pid 42");
    };
    const auto result = sv::run_claude_port_fix(catalog, catalog.at("services").at(0), std::nullopt, deps);
    LAPILLI_CHECK(result.ok);
    LAPILLI_CHECK_EQ(result.action, std::string("claude-port-fix"));
    LAPILLI_CHECK_EQ(result.port, std::optional<long long>(8080));
    LAPILLI_CHECK_EQ(result.stdout_text, std::string("killed pid 42"));
    LAPILLI_CHECK_EQ(result.stderr_text, std::string(""));
    LAPILLI_CHECK_EQ(joined(seen.at(0).argv), std::string("claude.exe -p"));
    LAPILLI_CHECK_EQ(lapilli::fs::to_posix(*seen[0].cwd), std::string("C:/repo/stack"));
    LAPILLI_CHECK(seen[0].env == excubitor::process::EnvList({{"CLAUDE_CODE_GIT_BASH_PATH", "C:/Git/bin/bash.exe"}}));
    LAPILLI_CHECK_EQ(*seen[0].stdin_data, *result.prompt);
    LAPILLI_CHECK_EQ(seen[0].timeout.count(), 120000LL);

    deps.run = [](const Spec&) { return exited(3); };
    const auto failed = sv::run_claude_port_fix(catalog, catalog.at("services").at(0), std::nullopt, deps);
    LAPILLI_CHECK(!failed.ok);
    LAPILLI_CHECK_EQ(failed.stderr_text, std::string("claude exited 3"));

    deps.run = [](const Spec&) {
        Result result;
        result.spawn_error = lapilli::process::SpawnError{lapilli::process::SpawnErrorKind::not_found, "ENOENT", "not found"};
        return result;
    };
    LAPILLI_CHECK_EQ(sv::run_claude_port_fix(catalog, catalog.at("services").at(0), std::nullopt, deps).stderr_text,
                     std::string("\nspawn error: spawn claude.exe ENOENT"));
}

LAPILLI_TEST("ServiceExecutor: compose gets the env and the version, claude-port-fix and the Android status are routed") {
    TempDir dir;
    dir.write("compose.yaml", "services:\n  api: {}\n");
    excubitor::process::ProcessRegistry registry;
    std::vector<Spec> docker;
    std::vector<Spec> claude;
    bool inject_fails = false;
    sv::ServiceExecutorDeps deps;
    deps.catalog = [&] {
        Json catalog = lapilli::json::parse(R"({"services":[{"code":"phone","runtime":"android"}]})");
        Json stack = compose_service(dir);
        stack["required_env"] = Json::array({"TOKEN"});
        catalog["services"].push_back(stack);
        return catalog;
    };
    deps.registry = &registry;
    deps.inject_env = [&](const Json&) {
        if (inject_fails) throw std::runtime_error("vault unavailable");
        return excubitor::process::EnvList{{"TOKEN", "t"}};
    };
    deps.version = [](const Json&) { return std::string("2.0.0"); };
    deps.compose.temp_root = [&] { return lapilli::fs::from_utf8(dir.str()); };
    deps.compose.run = [&](const Spec& spec) {
        docker.push_back(spec);
        return exited(0, "up");
    };
    deps.claude.run = [&](const Spec& spec) {
        claude.push_back(spec);
        return exited(0, "done");
    };
    sv::ServiceExecutor executor(deps);
    const auto request = [](const std::string& code, const std::string& action, Json parameters = nullptr) {
        sv::Request out;
        out.operation_id = "11111111-1111-4111-8111-111111111111";
        out.target_kind = "service";
        out.code = code;
        out.action = action;
        out.actor = "test";
        out.parameters = std::move(parameters);
        return out;
    };

    const Json started = executor.execute(request("stack", "start"));
    LAPILLI_CHECK(started.at("ok").get<bool>());
    LAPILLI_CHECK(docker.at(0).env == excubitor::process::EnvList({{"TOKEN", "t"},
                                                                    {"EXCUBITOR_SERVICE_VERSION", "2.0.0"},
                                                                    {"VITE_EXCUBITOR_SERVICE_VERSION", "2.0.0"}}));
    LAPILLI_CHECK(executor.execute(request("stack", "stop")).at("ok").get<bool>());
    LAPILLI_CHECK(docker.at(1).env.empty());

    inject_fails = true;
    const Json refused = executor.execute(request("stack", "restart"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(refused.at("payload").at("value")),
                     std::string(R"({"ok":false,"stdout":"","stderr":"vault unavailable","exit_code":-1,"command":"resolveStartupEnv"})"));
    LAPILLI_CHECK_EQ(docker.size(), std::size_t(2));

    const Json fixed = executor.execute(request("stack", "claude-port-fix", lapilli::json::parse(R"({"prompt":"note"})")));
    LAPILLI_CHECK(fixed.at("ok").get<bool>());
    LAPILLI_CHECK_EQ(fixed.at("payload").at("value").at("stdout").get<std::string>(), std::string("done"));
    LAPILLI_CHECK(claude.at(0).stdin_data->find("Operator note:\nnote") != std::string::npos);
    LAPILLI_CHECK(registry.desired("stack") == excubitor::process::ProcessRegistry::DesiredState::stopped);

    // The Android status needs a device: a bad config fails the operation (the dispatcher turns it into OPERATION_FAILED).
    LAPILLI_CHECK_EQ(throws_message([&] { executor.execute(request("phone", "status")); }), std::string("Invalid android config: expected object"));
    const Json phone = executor.execute(request("phone", "start"));
    LAPILLI_CHECK_EQ(phone.at("error").at("code").get<std::string>(), std::string("CONTROL_FAILED"));
    LAPILLI_CHECK_EQ(phone.at("error").at("message").get<std::string>(), std::string("Invalid android config: expected object"));
}
