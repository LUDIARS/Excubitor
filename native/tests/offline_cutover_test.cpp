// Domain: test-environment
#include "common/env.hpp"
#include "support/test_support.hpp"
#include <lapilli/process.hpp>
#include <lapilli/test/check.hpp>

LAPILLI_TEST("Offline cutover cannot activate an unsupervised fixture or an invalid CLI operation") {
    excubitor::test::TempDir dir;
    lapilli::process::Spec spec;
    spec.cwd = dir.str();
    spec.env_mode = lapilli::process::EnvMode::empty;
    spec.timeout = std::chrono::seconds(5);
    spec.argv = {excubitor::env::get("EX_TEST_BACKEND").value(),"--fixture-supervised"};
    LAPILLI_CHECK_EQ(lapilli::process::run(spec).exit_code,2);
    spec.argv = {excubitor::env::get("EX_TEST_CTL").value(),"--not-a-command"};
    auto result = lapilli::process::run(spec);
    LAPILLI_CHECK(!result.spawn_error && result.exit_code > 0);
    LAPILLI_CHECK(!std::filesystem::exists(*spec.cwd / "data"));
}
