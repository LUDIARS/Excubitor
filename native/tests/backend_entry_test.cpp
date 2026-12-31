// Domain: http-api
#include "support/test_support.hpp"
#include <lapilli/process.hpp>
#include <lapilli/test/check.hpp>

LAPILLI_TEST("Production rejects fixture switches and fixture cannot bind the owner port") {
    excubitor::test::TempDir dir;
    lapilli::process::Spec spec;
    spec.cwd = lapilli::fs::from_utf8(dir.str());
    spec.env_mode = lapilli::process::EnvMode::replace;
    spec.env = {{"EXCUBITOR_PORT",std::to_string(EXCUBITOR_OWNER_DENY_PORT)}};
    spec.timeout = std::chrono::seconds(5);
    spec.argv = {BACKEND_EXE,"--fixture-collect"};
    LAPILLI_CHECK_EQ(lapilli::process::run(spec).exit_code,2);
    spec.argv = {FIXTURE_EXE,"--fixture-collect"};
    LAPILLI_CHECK_EQ(lapilli::process::run(spec).exit_code,2);
    LAPILLI_CHECK(!std::filesystem::exists(*spec.cwd / "data"));
}
