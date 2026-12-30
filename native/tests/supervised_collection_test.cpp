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
