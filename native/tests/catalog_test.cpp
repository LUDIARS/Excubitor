// Domain: catalog
// YAML values, schema output and catalog assembly. js-yaml results recorded from js-yaml 4.3.2.
#include "catalog/catalog_schema.hpp"
#include "catalog/fragment_trust.hpp"
#include "catalog/fragments.hpp"
#include "catalog/loader.hpp"
#include "catalog/roots.hpp"
#include "catalog/yaml_js.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <cmath>

using namespace excubitor;
using excubitor::test::FakeEnv;
using excubitor::test::TempDir;
using Json = lapilli::Json;

namespace {

std::string js(const Json& value) { return lapilli::json::stringify(value); }

std::string scalar(const std::string& text) { return js(catalog::resolve_plain_scalar(text)); }

catalog::FragmentContext context_for(const TempDir& root, const FakeEnv& env) {
    catalog::FragmentContext context;
    context.env = &env;
    context.cwd = root.file("Excubitor");
    context.ars_root = catalog::ars_root(env, context.cwd);
    context.domain_root = ".example.test";
    return context;
}

} // namespace

LAPILLI_TEST("plain scalars resolve as js-yaml 4.3 does") {
    for (const char* text : {"~", "null", "Null", ""}) LAPILLI_CHECK_EQ(scalar(text), std::string("null"));
    LAPILLI_CHECK_EQ(scalar("TRUE"), std::string("true"));
    LAPILLI_CHECK_EQ(scalar("False"), std::string("false"));
    LAPILLI_CHECK_EQ(scalar("yes"), std::string("\"yes\""));
    LAPILLI_CHECK_EQ(scalar("-0"), std::string("0"));
    LAPILLI_CHECK_EQ(scalar("012"), std::string("12"));
    LAPILLI_CHECK_EQ(scalar("08"), std::string("8"));
    LAPILLI_CHECK_EQ(scalar("0x1F"), std::string("31"));
    LAPILLI_CHECK_EQ(scalar("0o17"), std::string("15"));
    LAPILLI_CHECK_EQ(scalar("0b101"), std::string("5"));
    LAPILLI_CHECK_EQ(scalar("+12"), std::string("12"));
    LAPILLI_CHECK_EQ(scalar("1e3"), std::string("1000"));
    LAPILLI_CHECK_EQ(scalar(".5"), std::string("0.5"));
    LAPILLI_CHECK_EQ(scalar("0.1e-7"), std::string("1e-8"));
    for (const char* text : {"1_000", "1_", "_1", "0x", "12abc", "1.2.3"}) {
        LAPILLI_CHECK_EQ(scalar(text), js(Json(text)));
    }
    LAPILLI_CHECK(std::isinf(catalog::resolve_plain_scalar("-.Inf").get<double>()));
    LAPILLI_CHECK(std::isnan(catalog::resolve_plain_scalar(".NaN").get<double>()));
    LAPILLI_CHECK(catalog::resolve_plain_scalar("2024-01-02").is_binary());
}

LAPILLI_TEST("mappings: string keys, JavaScript key order, merge keys, quoted scalars") {
    const auto value = catalog::load_yaml(
        "b: 2\n1: x\na: {c: 1}\n10: y\nbase: &b {p: 1, q: 2}\nm:\n  <<: *b\n  q: 3\n? [1, 2]\n: arr\nnull: n\n"
        "true: t\n3.0: f\nquoted: '012'\nblock: |\n  text\n");
    LAPILLI_CHECK_EQ(js(*value), std::string(R"({"1":"x","3":"f","10":"y","b":2,"a":{"c":1},"base":{"p":1,"q":2},)"
                                             R"("m":{"p":1,"q":3},"1,2":"arr","null":"n","true":"t","quoted":"012","block":"text\n"})"));
}

LAPILLI_TEST("duplicate keys, several documents and empty streams") {
    LAPILLI_CHECK_THROWS_AS(catalog::load_yaml("a: 1\na: 2\n"), catalog::YamlError);
    LAPILLI_CHECK_THROWS_AS(catalog::load_yaml("a: 1\n---\nb: 2\n"), catalog::YamlError);
    LAPILLI_CHECK(!catalog::load_yaml("").has_value());
    LAPILLI_CHECK(!catalog::load_yaml("# only a comment\n").has_value());
    LAPILLI_CHECK_THROWS_AS(catalog::load_yaml("a: [1,\n"), catalog::YamlError);
}

LAPILLI_TEST("ServiceSchema fills defaults in schema order and strips unknown keys") {
    zod::Context issues;
    const auto service = zod::safe_parse(
        catalog::service_schema(),
        lapilli::json::parse(R"({"runtime":"node","name":"N","code":"c","unknown":1,"health":{"type":"http"},)"
                             R"("ergo_watch":{},"log_sources":[{"file":"f","docker":"d"},{"process":"both"}]})"),
        issues);
    LAPILLI_CHECK(service.has_value());
    LAPILLI_CHECK_EQ(js(*service),
                     std::string(R"({"code":"c","name":"N","disabled":false,"develop_derived":false,"monitor_only":false,)"
                                 R"("runtime":"node","depends_on":[],"autostart":false,"allow_hot_reload":false,)"
                                 R"("restart_policy":"no","max_restart":5,"health":{"type":"http","args":[],"interval_sec":30,)"
                                 R"("grace_period_sec":10},"log_sources":[{"docker":"d"},{"process":"both"}],"required_env":[],)"
                                 R"("ergo_watch":{"private":false}})"));
    for (const char* bad : {R"({"code":"c","name":"N","runtime":"rust"})", R"({"code":"c","name":"N","runtime":"node","port":1.5})",
                            R"({"code":"c","name":"N","runtime":"node","port":null})",
                            R"({"code":"c","name":"N","runtime":"node","env":{"A":1}})",
                            R"({"code":"c","name":"N","runtime":"android","android":{"adb":"a","serial":"s","apk":"x","package":"a.b","activity":".A","extra":1}})",
                            R"({"code":"c","name":"N","runtime":"node","viewer":{"entry_path":"//x"}})"}) {
        zod::Context bad_issues;
        LAPILLI_CHECK(!zod::safe_parse(catalog::service_schema(), lapilli::json::parse(bad), bad_issues).has_value());
        LAPILLI_CHECK(bad_issues.first_issue().has_value());
    }
}

LAPILLI_TEST("load_catalog: trust, worktrees, conflicts, broken files and the runtime config") {
    TempDir root;
    root.write("Excubitor/excubitor.config.yaml",
               "monitor:\n  health_interval_sec: 30\nnetwatch:\n  home_country: jp\nglobal:\n  env:\n    ROOT: ${ARS_ROOT}\n");
    root.write("Alpha/excubitor.catalog.yaml",
               "services:\n  - code: alpha\n    name: Alpha\n    runtime: node\n    port: 4000\n    cwd: ${ARS_ROOT}/Alpha\n"
               "    env: {DOMAIN: \"api${DOMAIN_ROOT}\"}\n  - code: invalid\n    name: Invalid\n    runtime: node\n    port: x\n");
    root.write("Beta/excubitor.catalog.yaml", "services:\n  - {code: shared, name: B, runtime: node}\n  - {code: beta, name: B, runtime: app}\n");
    root.write("Beta/.git/config", "[core]\n\tbare = false\n[remote \"origin\"]\n\turl = https://github.com/LUDIARS/Beta.git\n");
    root.write("Gamma/excubitor.catalog.yaml", "services:\n  - {code: shared, name: G, runtime: node}\n");
    root.write("Gamma/.git/config", "[remote \"origin\"]\n  url = git@github.com:ludiars/Gamma.git\n");
    root.write("Untrusted/excubitor.catalog.yaml", "services:\n  - {code: untrusted, name: U, runtime: node}\n");
    root.write("Untrusted/.git/config", "[remote \"origin\"]\n\turl = https://github.com/someone/Untrusted.git\n");
    root.write("Worktree/excubitor.catalog.yaml", "services:\n  - {code: worktree, name: W, runtime: node}\n");
    root.write("Worktree/.git", "gitdir: ../Beta/.git/worktrees/x\n");
    root.write("Shape/excubitor.catalog.yaml", "services: {}\n");
    root.write("Shape/.git/config", "[remote \"origin\"]\n\turl = https://github.com/LUDIARS/Shape.git\n");

    FakeEnv env({{"EXCUBITOR_TRUSTED_FRAGMENT_REPOS", " alpha , "}});
    const catalog::FragmentContext context = context_for(root, env);
    LAPILLI_CHECK_EQ(context.ars_root, root.str());

    const auto files = catalog::fragment_files(context);
    LAPILLI_CHECK_EQ(files.size(), std::size_t(5));
    LAPILLI_CHECK_EQ(files.front(), root.str() + "/Alpha/excubitor.catalog.yaml");

    const catalog::LoadedCatalog loaded = catalog::load_catalog(context, root.file("Excubitor/excubitor.config.yaml"));
    const Json& services = loaded.catalog["services"];
    LAPILLI_CHECK_EQ(services.size(), std::size_t(2));
    LAPILLI_CHECK_EQ(services[0]["code"].get<std::string>(), std::string("alpha"));
    LAPILLI_CHECK_EQ(services[0]["cwd"].get<std::string>(), root.str() + "/Alpha");
    LAPILLI_CHECK_EQ(services[0]["env"]["DOMAIN"].get<std::string>(), std::string("api.example.test"));
    LAPILLI_CHECK_EQ(services[1]["code"].get<std::string>(), std::string("beta"));
    LAPILLI_CHECK_EQ(loaded.catalog["monitor"]["health_interval_sec"].get<double>(), 30.0);
    LAPILLI_CHECK_EQ(loaded.catalog["monitor"]["inventory_interval_sec"].get<double>(), 300.0);
    LAPILLI_CHECK_EQ(loaded.catalog["netwatch"]["home_country"].get<std::string>(), std::string("JP"));
    LAPILLI_CHECK_EQ(loaded.catalog["global"]["env"]["ROOT"].get<std::string>(), root.str());
    LAPILLI_CHECK_EQ(js(loaded.catalog["project_versions"]), std::string("{}"));
    std::string keys;
    for (const auto& [key, unused] : loaded.catalog.items()) {
        (void)unused;
        keys += key + ",";
    }
    LAPILLI_CHECK_EQ(keys, std::string("project_versions,services,global,memory_monitor,docker,retention,log_store,"
                                       "monitor,federation,netwatch,dns_filter,"));
    LAPILLI_CHECK(!loaded.warnings.empty());
}

LAPILLI_TEST("the runtime config must be an object without services") {
    TempDir root;
    FakeEnv env;
    const catalog::FragmentContext context = context_for(root, env);
    root.write("Excubitor/a.yaml", "services: []\n");
    LAPILLI_CHECK_THROWS_AS(catalog::read_runtime_config(context, "a.yaml"), catalog::CatalogError);
    root.write("Excubitor/b.yaml", "- 1\n");
    LAPILLI_CHECK_THROWS_AS(catalog::read_runtime_config(context, "b.yaml"), catalog::CatalogError);
    root.write("Excubitor/c.yaml", "");
    LAPILLI_CHECK(catalog::read_runtime_config(context, "c.yaml").empty());
    root.write("Excubitor/d.yaml", "monitor:\n  health_interval_sec: 5\n");
    LAPILLI_CHECK_THROWS_AS(catalog::load_catalog(context, "d.yaml"), catalog::CatalogError);
}

LAPILLI_TEST("ars_root and interpolation") {
    FakeEnv explicit_root({{"EXCUBITOR_ARS_ROOT", " D:\\Work\\Ars\\ "}, {"LUDIARS_ROOT", "ignored"}});
    LAPILLI_CHECK_EQ(catalog::ars_root(explicit_root, "C:/x/Excubitor"), std::string("D:/Work/Ars"));
    FakeEnv empty_but_set({{"EXCUBITOR_ARS_ROOT", ""}, {"LUDIARS_ROOT", "ignored"}});
    LAPILLI_CHECK(catalog::ars_root(empty_but_set, "/srv/ars/Excubitor") != std::string("ignored"));
    LAPILLI_CHECK_EQ(catalog::interpolate_roots("${ARS_ROOT}/a ${DOMAIN_ROOT} ${ARS_ROOT}", "R", ".d"), std::string("R/a .d R"));
}

namespace {

std::string codes_of(const catalog::FragmentAggregate& aggregate) {
    std::string out;
    for (const auto& entry : aggregate.entries) out += entry.service["code"].get<std::string>() + (entry.trusted ? "+" : "-") + ",";
    return out;
}

const catalog::FragmentIssue* issue_of(const catalog::FragmentAggregate& aggregate, const std::string& kind) {
    for (const auto& issue : aggregate.issues) {
        if (issue.kind == kind) return &issue;
    }
    return nullptr;
}

} // namespace

LAPILLI_TEST("fragments: a cache keeps a broken file's last good services, a one-shot read drops them") {
    TempDir root;
    root.write("Alpha/excubitor.catalog.yaml", "services:\n  - {code: alpha, name: A, runtime: node}\n");
    root.write("Beta/excubitor.catalog.yaml", "services:\n  - {code: beta, name: B, runtime: node}\n");
    FakeEnv env({{"EXCUBITOR_TRUSTED_FRAGMENT_REPOS", "alpha,beta"}});
    catalog::FragmentCache cache;
    catalog::FragmentContext context = context_for(root, env);
    context.cache = &cache;
    LAPILLI_CHECK_EQ(codes_of(catalog::read_fragment_services(context)), std::string("alpha+,beta+,"));
    LAPILLI_CHECK_EQ(cache.files.size(), std::size_t(2));

    // An edit in progress: the YAML is broken, then the shape.
    root.write("Alpha/excubitor.catalog.yaml", "services:\n  - {code: alpha, name: [\n");
    auto retained = catalog::read_fragment_services(context);
    LAPILLI_CHECK_EQ(codes_of(retained), std::string("alpha+,beta+,"));
    LAPILLI_CHECK(issue_of(retained, "yaml-parse") != nullptr && issue_of(retained, "yaml-parse")->retained);
    root.write("Alpha/excubitor.catalog.yaml", "services: {}\n");
    retained = catalog::read_fragment_services(context);
    LAPILLI_CHECK_EQ(codes_of(retained), std::string("alpha+,beta+,"));
    LAPILLI_CHECK(issue_of(retained, "document-shape")->retained);

    catalog::FragmentContext one_shot = context_for(root, env);
    const auto dropped = catalog::read_fragment_services(one_shot);
    LAPILLI_CHECK_EQ(codes_of(dropped), std::string("beta+,"));
    LAPILLI_CHECK(!issue_of(dropped, "document-shape")->retained);

    // A fixed file replaces the copy; a removed file is forgotten.
    root.write("Alpha/excubitor.catalog.yaml", "services:\n  - {code: alpha2, name: A, runtime: node}\n");
    LAPILLI_CHECK_EQ(codes_of(catalog::read_fragment_services(context)), std::string("alpha2+,beta+,"));
    std::filesystem::remove(lapilli::fs::from_utf8(root.file("Beta/excubitor.catalog.yaml")));
    LAPILLI_CHECK_EQ(codes_of(catalog::read_fragment_services(context)), std::string("alpha2+,"));
    LAPILLI_CHECK_EQ(cache.files.size(), std::size_t(1));
    LAPILLI_CHECK_EQ(cache.trust.size(), std::size_t(1));

    // A broken file that was never read whole gives nothing, and says so.
    root.write("Gamma/excubitor.catalog.yaml", "services: [\n");
    const auto fresh = catalog::read_fragment_services(context);
    LAPILLI_CHECK_EQ(codes_of(fresh), std::string("alpha2+,"));
    LAPILLI_CHECK(!issue_of(fresh, "yaml-parse")->retained);
}

LAPILLI_TEST("fragments: a root that cannot be listed keeps its cached files with the trust last resolved") {
    TempDir root;
    TempDir extra;
    extra.write("Delta/excubitor.catalog.yaml", "services:\n  - {code: delta, name: D, runtime: node}\n");
    extra.write("Omega/excubitor.catalog.yaml", "services:\n  - {code: omega, name: O, runtime: node}\n");
    FakeEnv env({{"EXCUBITOR_TRUSTED_FRAGMENT_REPOS", "delta"}, {"EXCUBITOR_FRAGMENT_DIRS", extra.str()}});
    catalog::FragmentCache cache;
    catalog::FragmentContext context = context_for(root, env);
    context.cache = &cache;
    LAPILLI_CHECK_EQ(codes_of(catalog::read_fragment_services(context)), std::string("delta+,omega-,"));

    const std::string moved = extra.str() + "-away";
    std::filesystem::rename(lapilli::fs::from_utf8(extra.str()), lapilli::fs::from_utf8(moved));
    const auto retained = catalog::read_fragment_services(context);
    std::filesystem::rename(lapilli::fs::from_utf8(moved), lapilli::fs::from_utf8(extra.str()));
    LAPILLI_CHECK_EQ(codes_of(retained), std::string("delta+,omega-,"));
    const auto* issue = issue_of(retained, "root-read");
    LAPILLI_CHECK(issue != nullptr && issue->retained && issue->source == extra.str());
}
