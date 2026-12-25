// Domain: release
// Stage 6g: the distributions of releases/*.yaml (src/release/*.test.ts) and the administrator's commands. Against the Node version:
// tests/parity/release-parity.mjs.
#include "backend/release_routes.hpp"
#include "catalog/yaml_js.hpp"
#include "release/build.hpp"
#include "release/launcher.hpp"
#include "release/manifest.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

using namespace excubitor;
using namespace excubitor::release;
using lapilli::Json;

namespace {

Json manifest_of(const std::string& yaml) { return parse_manifest(catalog::load_yaml(yaml).value()); }

std::string refusal(const std::string& yaml) {
    try {
        (void)manifest_of(yaml);
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(accepted)";
}

const std::string kManifest =
    "name: demo\nprimary: app\noutput_dir: out\ncomponents:\n"
    "  - {code: app, role: primary, path: app, build: [one, two], include: [dist, gone]}\n"
    "  - {code: tool, role: cli, path: tool, build: [three], include: [bin], prod_install: false, bin_name: tool, bin_entry: bin/tool.mjs}\n";

struct Fixture {
    test::TempDir dir;
    std::vector<std::string> ran;
    std::string failing;
    BuildOptions options;

    Fixture() {
        dir.write("app/dist/index.js", "app");
        dir.write("app/package.json", R"({"version":"1.2.3"})");
        dir.write("tool/bin/tool.mjs", "tool");
        options.root = dir.str();
        options.built_at = "2026-01-01T00:00:00.000Z";
        options.run = [this](const std::string& command, const std::string&) {
            ran.push_back(command);
            process::ExecResult result;
            result.ok = command != failing;
            result.code = result.ok ? 0 : 7;
            result.stderr_text = "said by " + command;
            return result;
        };
        options.archive = [](const std::string&, const std::string&) { return std::optional<std::string>(); };
    }
    [[nodiscard]] bool there(const std::string& path) const { return std::filesystem::exists(lapilli::fs::from_utf8(dir.file(path))); }
};

} // namespace

LAPILLI_TEST("a manifest gets its defaults and exactly one primary component") {
    const Json manifest = manifest_of("name: x\nprimary: a\ncomponents: [{code: a, role: primary}]\n");
    LAPILLI_CHECK_EQ(manifest["components"][0].dump(), R"({"code":"a","role":"primary","build":[],"include":["dist","package.json","package-lock.json"],"prod_install":true})");
    LAPILLI_CHECK_EQ(manifest["start_command"].dump(), R"({"cmd":"node","args":["dist/index.js"]})");
    LAPILLI_CHECK_EQ(manifest["output_dir"].get<std::string>(), "dist/releases");
    LAPILLI_CHECK(refusal("name: x\nprimary: a\ncomponents: [{code: a, role: lib}]\n").find("ちょうど 1 つ") != std::string::npos);
    LAPILLI_CHECK(refusal("name: x\nprimary: b\ncomponents: [{code: a, role: primary}]\n").find("一致しない") != std::string::npos);
    LAPILLI_CHECK(refusal("name: x\nprimary: a\ncomponents: [{code: a, role: primary}, {code: b, role: cli}]\n").find("bin_name") != std::string::npos);
    LAPILLI_CHECK(refusal("name: x\nprimary: a\ncomponents: []\n") != "(accepted)");
}

LAPILLI_TEST("names that become file names are plain") {
    for (const char* good : {"1.2.3", "v1", "a_b+c-d", "0"}) LAPILLI_CHECK(is_identifier(good));
    for (const std::string& bad : {std::string(), std::string("../x"), std::string("a/b"), std::string("a b"), std::string(".x"), std::string("-x"), std::string("a\n"), std::string(65, 'a'), std::string("a\"")}) LAPILLI_CHECK(!is_identifier(bad));
}

LAPILLI_TEST("the starters call the machine's node or the one that goes with them") {
    LauncherOptions options;
    options.name = "demo";
    options.display_name = "Demo";
    options.version = "1";
    options.start_cmd = "node";
    options.start_args = {"dist/index.js", "--x"};
    options.cli_bins = {{"tool", "packages/tool", "bin/tool.mjs"}};
    LAPILLI_CHECK(start_bat(options).find("\r\nnode dist\\index.js --x %*\r\n") != std::string::npos);
    LAPILLI_CHECK(start_sh(options).find("\nexec node dist/index.js --x \"$@\"\n") != std::string::npos);
    LAPILLI_CHECK_EQ(shim_bat(options.cli_bins[0], false), "@echo off\r\nnode \"%~dp0..\\packages\\tool\\bin\\tool.mjs\" %*\r\n");
    LAPILLI_CHECK(shim_sh(options.cli_bins[0], true).find("exec \"$DIR/../runtime/node\" \"$DIR/../packages/tool/bin/tool.mjs\"") != std::string::npos);
    LAPILLI_CHECK(readme(options).find("Node.js 22+") != std::string::npos);
    options.bundled_node = true;
    LAPILLI_CHECK(start_bat(options).find("\"%ROOT%runtime\\node.exe\" dist") != std::string::npos);
    LAPILLI_CHECK(readme(options).find("Node.js 22+") == std::string::npos);
}

LAPILLI_TEST("a build runs the steps, the primary's last, copies what is there and starts from its own folder") {
    Fixture f;
    f.dir.write("out/demo-1.2.3/old.txt", "from before");
    const Json result = build_release(manifest_of(kManifest), f.options);
    LAPILLI_CHECK_EQ(result["errors"].dump(), "[]");
    LAPILLI_CHECK(f.ran == (std::vector<std::string>{"three", "one", "two", "npm ci --omit=dev --no-audit --no-fund"}));
    LAPILLI_CHECK_EQ(result["assemble"][0]["missing"].dump(), R"(["gone"])");
    for (const char* file : {"app/dist/index.js", "packages/tool/bin/tool.mjs", "bin/tool", "bin/tool.cmd", "start.sh", "start.bat", "README.txt", "VERSION.json"}) LAPILLI_CHECK(f.there(std::string("out/demo-1.2.3/") + file));
    LAPILLI_CHECK(!f.there("out/demo-1.2.3/old.txt"));
    LAPILLI_CHECK_EQ(result["stage"].get<std::string>(), "done");
}

LAPILLI_TEST("a failed step stops the build before anything is written") {
    Fixture f;
    f.failing = "one";
    const Json result = build_release(manifest_of(kManifest), f.options);
    LAPILLI_CHECK_EQ(result["stage"].get<std::string>(), "build");
    LAPILLI_CHECK_EQ(result["errors"][0].get<std::string>(), "component \"app\": build 失敗: one (code 7)");
    LAPILLI_CHECK_EQ(f.ran.size(), 2u);
    LAPILLI_CHECK(!f.there("out"));
}

LAPILLI_TEST("an unfit name or version and a repository that is not there stop it before a step runs") {
    Fixture f;
    f.options.version = "../up";
    LAPILLI_CHECK_EQ(build_release(manifest_of(kManifest), f.options)["errors"].dump(), R"(["invalid version: expected release identifier"])");
    f.options.version = std::nullopt;
    f.dir.write("app/package.json", R"({"version":"1/2"})");
    LAPILLI_CHECK_EQ(build_release(manifest_of(kManifest), f.options)["errors"].dump(), R"(["invalid primary version: expected release identifier"])");
    LAPILLI_CHECK_EQ(build_release(manifest_of("name: x\nprimary: a\ncomponents: [{code: a, role: primary}]\n"), f.options)["stage"].get<std::string>(), "plan");
    LAPILLI_CHECK(f.ran.empty());
}

LAPILLI_TEST("a folder with an odd name is zipped as it is") {
    test::TempDir dir;
    dir.write("it's [a] name/one.txt", "one");
    const auto failed = archive_bundle(dir.file("it's [a] name"), dir.file("made.zip"));
    // Not every machine has a zip program.
    if (!failed) LAPILLI_CHECK(std::filesystem::file_size(lapilli::fs::from_utf8(dir.file("made.zip"))) > 0);
}

LAPILLI_TEST("a second build while one is under way is refused, whatever it is of") {
    Fixture f;
    f.dir.write("releases/demo.yaml", kManifest);
    backend::ApiRouterOptions options;
    options.new_id = [] { return std::string("request"); };
    options.now_ms = [] { return 0LL; };
    options.log = [](int, const std::string&, const Json&) {};
    backend::ApiRouter router(options);
    const auto build = [&router] {
        backend::LocalRequest request;
        request.method = "POST";
        request.target = request.path = "/api/v1/releases/demo/build";
        request.headers = {{"Host", "localhost:17332"}, {"Content-Type", "application/json"}};
        request.body = R"({"version":"../up"})";
        const auto refused = router.handle(request);
        request.body = R"({"skipBuild":true,"skipInstall":true,"skipArchive":true})";
        return std::pair(refused->status, router.handle(request).value());
    };
    std::optional<backend::LocalResponse> second;
    backend::ReleaseRoutesDeps deps;
    deps.root = f.dir.str();
    // The catalog is read while the build has its place.
    deps.catalog = [&] {
        if (!second) {
            second.emplace();
            second = build().second;
        }
        return Json{{"services", Json::array()}};
    };
    deps.log = options.log;
    backend::add_release_routes(router, deps);
    const auto [invalid, first] = build();
    LAPILLI_CHECK_EQ(invalid, 400);
    LAPILLI_CHECK_EQ(first.status, 200);
    LAPILLI_CHECK_EQ(second.value().status, 409);
    LAPILLI_CHECK_EQ(second.value().body, std::string(R"({"error":"build_in_progress"})"));
    // The end of the first gave the place back.
    LAPILLI_CHECK_EQ(build().second.status, 200);
}

LAPILLI_TEST("a build that cannot begin is the request's fault, one that fails is not; both say so") {
    Fixture f;
    f.dir.write("releases/demo.yaml", "name: demo\nprimary: a\ncomponents: [{code: a, role: primary}]\n");
    f.dir.write("releases/other.yaml", "name: demo\nprimary: a\ncomponents: [{code: a, role: primary}]\n");
    f.dir.write("releases/broken.yaml", "name: broken\nprimary: app\noutput_dir: out\ncomponents:\n  - {code: app, role: primary, path: app, build: [\"exit 3\"], include: [dist]}\n");
    backend::ApiRouterOptions options;
    options.new_id = [] { return std::string("request"); };
    options.now_ms = [] { return 0LL; };
    options.log = [](int, const std::string&, const Json&) {};
    backend::ApiRouter router(options);
    backend::ReleaseRoutesDeps deps;
    deps.root = f.dir.str();
    deps.catalog = [] { return Json{{"services", Json::array()}}; };
    deps.log = options.log;
    backend::add_release_routes(router, deps);
    const auto ask = [&router](const char* method, const std::string& path) {
        backend::LocalRequest request;
        request.method = method;
        request.target = request.path = "/api/v1/releases" + path;
        request.headers = {{"Host", "localhost:17332"}, {"Content-Type", "application/json"}};
        request.body = "{}";
        const auto answer = router.handle(request).value();
        return std::pair(answer.status, lapilli::json::parse(answer.body));
    };
    const auto unfit = ask("POST", "/demo/build");
    LAPILLI_CHECK_EQ(unfit.first, 400);
    LAPILLI_CHECK_EQ(unfit.second["error"].get<std::string>(), "invalid_plan");
    LAPILLI_CHECK_EQ(unfit.second["stage"].get<std::string>(), "plan");
    const auto failed = ask("POST", "/broken/build");
    LAPILLI_CHECK_EQ(failed.first, 500);
    LAPILLI_CHECK_EQ(failed.second["error"].get<std::string>(), "build_failed");
    LAPILLI_CHECK(!failed.second["errors"].empty());
    // Listed under a name that no route finds it by.
    const Json listed = ask("GET", "").second["releases"];
    for (const Json& item : listed) {
        if (item["name"] == "other") LAPILLI_CHECK(item["error"].get<std::string>().find("not the file's name") != std::string::npos);
    }
    LAPILLI_CHECK_EQ(listed.size(), 3u);
}
