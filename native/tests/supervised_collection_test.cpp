// Domain: test-environment
#include "supervisor/excubitor_backend.hpp"
#include "backend/http_relay.hpp"
#include "backend/host_collector.hpp"
#include "db/excubitor_schema.hpp"
#include "support/test_support.hpp"
#include <lapilli/process.hpp>
#include <lapilli/test/check.hpp>
using namespace excubitor;

LAPILLI_TEST("Supervised fixture requires its own lifecycle owner and instance token") {
    test::TempDir dir;
    lapilli::process::Spec spec;
    spec.argv = {FIXTURE_EXE,"--fixture-supervised"};
    spec.cwd = dir.str();
    spec.env_mode = lapilli::process::EnvMode::replace;
    spec.env = {{"EXCUBITOR_LIFECYCLE_OWNER","fixture-supervisor"}};
    spec.timeout = std::chrono::seconds(5);
    LAPILLI_CHECK_EQ(lapilli::process::run(spec).exit_code,2);
    spec.argv[0] = BACKEND_EXE;
    LAPILLI_CHECK_EQ(lapilli::process::run(spec).exit_code,2);
}

LAPILLI_TEST("A marked collector commits once and cannot write after shutdown") {
    test::TempDir dir;
    dir.write("data/observation-fixture.sqlite","");
    db::Database database(dir.file("data/observation-fixture.sqlite"),true);
    db::ensure_excubitor_schema(database);
    database.exec("PRAGMA application_id=0x45584631");
    using Writer = backend::HostCollector;
    Writer writer(dir.str(), Writer::Store::fixture);
    memory::Millis at = 10000;
    auto tick = [&] {
        return writer.poll({{"enabled",true},{"interval_sec",10},{"retention_hours",1}},[&]{return at;},
            [](memory::Millis) {return backend::HostReading{1024,256,1,{},{}};});
    };
    LAPILLI_CHECK(tick() == Writer::Result::stored);
    LAPILLI_CHECK(tick() == Writer::Result::skipped);
    writer.stop();
    at += 20000;
    LAPILLI_CHECK(tick() == Writer::Result::skipped);
    auto rows = database.all("SELECT rss_bytes FROM memory_samples");
    LAPILLI_CHECK(rows.size() == 1 && db::as_integer(rows[0][0]) == 768);
}

LAPILLI_TEST("Supervisor starts a Node-free collection child, checks readiness and releases its lease") {
    test::TempDir dir;
    dir.write("data/observation-fixture.sqlite","");
    const auto path = dir.file("data/observation-fixture.sqlite");
    {
        db::Database database(path,true);
        db::ensure_excubitor_schema(database);
        database.exec("PRAGMA application_id=0x45584631");
    }
    supervisor::BackendLaunchConfig config;
    config.root_dir = dir.str();
    config.stdout_path = dir.file("data/fixture.out");
    config.stderr_path = dir.file("data/fixture.err");
    config.native_backend_path = FIXTURE_EXE;
    {
        backend::RelayServer reserve({});
        config.port = reserve.listen();
    }
    auto deps = supervisor::default_backend_deps(config,supervisor::BackendProfile::isolated_collection);
    deps.readiness_timeout_ms = [] { return 5000LL; };
    supervisor::ExcubitorBackendController child(deps);
    const auto started = child.start();
    const auto health = deps.probe_health();
    const auto stopped = child.stop();
    LAPILLI_CHECK(started.at("state") == "running" && stopped.at("state") == "stopped");
    LAPILLI_CHECK(health.body && health.body->at("collection_ready") == true);
    LAPILLI_CHECK(health.body->at("pid") == started.at("pid"));
    LAPILLI_CHECK(health.body->at("instance_token") == started.at("instance_token"));
    backend::BackendLease recovered(dir.str());
    db::Database store(path,db::Database::Mode::read_only);
    LAPILLI_CHECK(!store.all("SELECT 1 FROM memory_samples WHERE source='host'").empty());
    LAPILLI_CHECK(!std::filesystem::exists(dir.file("data/excubitor.sqlite")));
}
