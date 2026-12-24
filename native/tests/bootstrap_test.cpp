// Domain: service-startup
// Stage 5g-2: a service's first checkout and its data (src/bootstrap/*.test.ts). A whole run beside the Node backend is
// native/tests/parity/operations-parity.mjs.
#include "bootstrap/bootstrap.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <stdexcept>

using namespace excubitor;
using excubitor::bootstrap::Json;
using operations::StepResult;
namespace json = lapilli::json;

namespace {

std::string refusal(const std::function<void()>& work) {
    try {
        work();
        return "ok";
    } catch (const std::exception& error) {
        return error.what();
    }
}

std::string manifest(const std::string& code, const std::string& setup = "scripts/setup.mjs") {
    return json::stringify(Json{{"version", 1}, {"service", code}, {"setup", setup}, {"data", Json{{"export", "scripts/export.mjs"}, {"import", "scripts/import.mjs"}}}});
}

/** A checkout "Web" of LUDIARS/Web whose git is made up. */
struct Site {
    test::TempDir dir;
    test::FakeEnv env;
    std::vector<std::string> ran;
    std::vector<StepResult> steps;
    std::string origin = "https://github.com/LUDIARS/Web.git";
    std::string dirty;
    bool running = false;
    bool autostart = false;
    bootstrap::HookResult hook;
    std::string home;

    Site() {
        std::error_code ec;
        home = lapilli::fs::to_posix(std::filesystem::canonical(lapilli::fs::from_utf8(dir.str()), ec));
        for (const char* script : {"setup", "export", "import"}) dir.write(std::string("Web/scripts/") + script + ".mjs", "x");
        dir.write("Web/.git/HEAD", "x");
        dir.write("Web/excubitor.bootstrap.json", manifest("web"));
        dir.write("Excubitor/x", "x");
        env.set("EXCUBITOR_TAILDROP_DIR", home + "/drop");
        dir.write("drop/moved.bundle", "the data");
    }

    operations::Outcome run(const std::string& action, const Json& meta) {
        const local_control::ServiceAdapter control([this](const local_control::RequestInput& input, const local_control::ClientOptions&) {
            ran.push_back(input.action + " " + input.target.code);
            if (input.action == "status") {
                return Json{{"ok", true}, {"payload", Json{{"kind", "service-status"}, {"state", running ? "running" : "stopped"}, {"running", running}}}};
            }
            const Json value{{"ok", true}, {"stdout", ""}, {"stderr", ""}, {"exit_code", 0}, {"command", ""}};
            return Json{{"ok", true}, {"payload", Json{{"kind", "control-result"}, {"value", value}}}};
        });
        const Json service{{"code", "web"}, {"repo", "LUDIARS/Web"}, {"cwd", home + "/Web"}, {"autostart", autostart}};
        Json services = Json::array();
        services.push_back(service);
        bootstrap::Deps deps;
        deps.env = &env;
        deps.root = home + "/Excubitor";
        deps.ars_root = home;
        deps.load_catalog = [&services] { return Json{{"services", services}}; };
        deps.control = &control;
        deps.exec = [this](const std::string&, const std::vector<std::string>& args, const std::string&, std::chrono::milliseconds, bool) {
            process::ExecResult result;
            result.ok = true;
            result.stdout_text = args.at(0) == "remote" ? origin + "\n" : args.at(0) == "branch" ? "main\n" : dirty;
            if (args.at(0) != "remote" && args.at(0) != "branch" && args.at(0) != "status") throw std::runtime_error("unexpected git " + args.at(0));
            return result;
        };
        deps.run_script = [this](const std::string& script, const std::vector<std::string>& args, const std::string&, const std::vector<std::pair<std::string, std::string>>&) {
            ran.push_back(script.substr(script.find_last_of("/\\") + 1));
            if (!args.empty() && args.at(0) == "--output") lapilli::fs::write_file(lapilli::fs::from_utf8(args.at(1)), "the data", false);
            return hook;
        };
        deps.service_token = [](const std::string&) -> std::string { throw std::runtime_error("no key"); };
        operations::Job job;
        job.operation.target.code = "web";
        job.operation.action = action;
        job.operation.source = "origin";
        job.operation.meta = meta;
        job.actor = "local";
        job.record = [this](const StepResult& step) { steps.push_back(step); };
        ran.clear();
        steps.clear();
        return bootstrap::run(job, &service, deps);
    }
    std::string story() const { return json::stringify(Json(ran)); }
};

Json from_web() { return Json{{"bootstrap", Json{{"repository", "LUDIARS/Web"}, {"start", true}}}}; }
Json artifact(const std::string& name, const std::string& sha256 = {}) {
    Json data{{"artifact", name}};
    if (!sha256.empty()) data["sha256"] = sha256;
    return Json{{"data", data}};
}

} // namespace

LAPILLI_TEST("the repository's contract: one per service, and never another one's in its place") {
    test::TempDir dir;
    for (const char* script : {"setup", "export", "import", "api/setup"}) dir.write(std::string("scripts/") + script + ".mjs", "x");
    dir.write("excubitor.bootstrap.json", manifest("web"));
    dir.write("excubitor.bootstrap.api.json", manifest("api", "scripts/api/setup.mjs"));
    const auto read = [&dir](const std::string& code) {
        std::string setup;
        const std::string error = refusal([&] { setup = bootstrap::read_manifest(dir.str(), code).setup; });
        return error == "ok" ? setup : "refused";
    };
    LAPILLI_CHECK_EQ(read("web"), std::string("scripts/setup.mjs"));
    LAPILLI_CHECK_EQ(read("api"), std::string("scripts/api/setup.mjs"));
    LAPILLI_CHECK_EQ(read("other"), std::string("refused"));
    LAPILLI_CHECK_EQ(read("../web"), std::string("refused"));
    dir.write("excubitor.bootstrap.web.json", "{");
    LAPILLI_CHECK_EQ(read("web"), std::string("refused"));
    dir.write("excubitor.bootstrap.web.json", manifest("api"));
    LAPILLI_CHECK_EQ(read("web"), std::string("refused"));
    for (const char* setup : {"scripts/none.mjs", "../setup.mjs", "scripts/../setup.mjs", "scripts/a.sh", "setup.mjs", "scripts/.mjs"}) {
        dir.write("excubitor.bootstrap.web.json", manifest("web", setup));
        LAPILLI_CHECK_EQ(read("web"), std::string("refused"));
    }
}

LAPILLI_TEST("a file of the checkout: regular, and inside it") {
    test::TempDir dir;
    dir.write("in/a.txt", "a");
    dir.write("out.txt", "b");
    LAPILLI_CHECK_EQ(refusal([&] { (void)bootstrap::contained_file(dir.file("in"), "a.txt"); }), std::string("ok"));
    LAPILLI_CHECK_EQ(refusal([&] { (void)bootstrap::contained_file(dir.file("in"), "../out.txt"); }), std::string("File escapes checkout"));
    LAPILLI_CHECK_EQ(refusal([&] { (void)bootstrap::contained_file(dir.str(), "in"); }), std::string("Expected a regular file: in"));
    LAPILLI_CHECK(refusal([&] { (void)bootstrap::contained_file(dir.str(), "none"); }).starts_with("ENOENT"));
}

LAPILLI_TEST("what a script is told of this Excubitor") {
    test::FakeEnv env;
    env.set("APPDATA", "/config");
    const auto told = [&env](const std::optional<std::string>& token) {
        Json out = Json::object();
        for (const auto& [name, value] : bootstrap::hook_env(env, token)) out[name] = value;
        return out;
    };
    LAPILLI_CHECK_EQ(told(std::nullopt)["EXCUBITOR_URL"].get<std::string>(), std::string("http://127.0.0.1:17332"));
    env.set("EXCUBITOR_PORT", "18000");
    LAPILLI_CHECK_EQ(told(std::nullopt)["EXCUBITOR_URL"].get<std::string>(), std::string("http://127.0.0.1:18000"));
    LAPILLI_CHECK(json::stringify(told("own-token")).find("own-token") != std::string::npos);
    env.set("EXCUBITOR_PORT", "80x");
    LAPILLI_CHECK(refusal([&] { (void)bootstrap::hook_env(env, std::nullopt); }) != "ok");
}

LAPILLI_TEST("the first checkout: setup before start, and only a stopped, clean, matching service") {
    Site site;
    LAPILLI_CHECK(!site.run("bootstrap", from_web()).error);
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web","setup.mjs","start web"])"));
    LAPILLI_CHECK_EQ(site.steps.back().step, std::string("start"));
    Json quiet = from_web();
    quiet["bootstrap"]["start"] = false;
    LAPILLI_CHECK(!site.run("bootstrap", quiet).error);
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web","setup.mjs"])"));

    site.hook.exit_code = 4;
    LAPILLI_CHECK_EQ(site.run("bootstrap", from_web()).error.value_or(""), std::string("setup: Service-owned script failed: scripts/setup.mjs (exit 4)"));
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web","setup.mjs"])"));
    site.hook = {};
    site.running = true;
    LAPILLI_CHECK(site.run("bootstrap", from_web()).error.value_or("").starts_with("preflight: Service must be confirmed stopped"));
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web"])"));
    site.running = false;
    site.autostart = true;
    LAPILLI_CHECK(site.run("bootstrap", from_web()).error.value_or("").starts_with("preflight: Bootstrap requires autostart=false"));
    site.autostart = false;
    site.dirty = " M a";
    LAPILLI_CHECK(site.run("bootstrap", from_web()).error.value_or("").starts_with("clone: Checkout is dirty"));
    site.dirty.clear();
    site.origin = "https://github.com/evil/Web.git";
    LAPILLI_CHECK_EQ(site.run("bootstrap", from_web()).error.value_or(""), std::string("clone: Checkout origin mismatch"));
    LAPILLI_CHECK_EQ(site.story(), std::string("[]"));
}

LAPILLI_TEST("moving the data: out once, and in only when it is what was sent") {
    Site site;
    const std::string digest = lapilli::crypto::sha256_hex("the data");
    LAPILLI_CHECK(!site.run("data-export", artifact("first")).error);
    LAPILLI_CHECK_EQ(site.steps.back().detail, "artifact=first sha256=" + digest);
    LAPILLI_CHECK(std::filesystem::exists(lapilli::fs::from_utf8(site.home + "/Excubitor/data/transfers/web/first.bundle")));
    LAPILLI_CHECK(site.run("data-export", artifact("first")).error.value_or("").find("already exists") != std::string::npos);
    LAPILLI_CHECK(!site.run("data-import", artifact("moved", digest)).error);
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web","import.mjs"])"));
    LAPILLI_CHECK_EQ(site.run("data-import", artifact("moved", std::string(64, 'a'))).error.value_or(""), std::string("data-import: Transfer checksum mismatch"));
    LAPILLI_CHECK(site.run("data-import", artifact("none", digest)).error.value_or("").starts_with("data-import: ENOENT"));
    LAPILLI_CHECK(site.run("data-import", artifact("../moved", digest)).error.has_value());
    LAPILLI_CHECK_EQ(site.story(), std::string(R"(["status web"])"));
}
