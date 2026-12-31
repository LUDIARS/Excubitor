// Domain: http-api
#include "backend/observation_owner.hpp"
#include "support/test_support.hpp"
#include <lapilli/process.hpp>
#include <lapilli/test/check.hpp>

LAPILLI_TEST("Backend lease excludes a second process until release") {
    excubitor::test::TempDir dir;
    lapilli::process::Spec probe;
    probe.argv = {OWNER_FIXTURE,dir.str()};
    probe.timeout = std::chrono::seconds(5);
    {
        excubitor::backend::BackendLease owner(dir.str());
        LAPILLI_CHECK_EQ(lapilli::process::run(probe).exit_code,1);
    }
    LAPILLI_CHECK_EQ(lapilli::process::run(probe).exit_code,0);
}
