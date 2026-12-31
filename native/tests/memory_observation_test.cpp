// Domain: resource-monitoring
#include "memory/observation.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::memory;

LAPILLI_TEST("Host metrics reject missing counters and calculate utilization from deltas") {
    LAPILLI_CHECK(host_used(100, 25) == 75);
    LAPILLI_CHECK(!host_used({}, 25));
    LAPILLI_CHECK(host_cpu({10,20}, {35,120}) == 75.0);
    LAPILLI_CHECK(!host_cpu({10,20}, {10,20}));
}

LAPILLI_TEST("Insufficient points cannot trigger a leak or sustained CPU alarm") {
    LAPILLI_CHECK(detect_leak({{1, 1024}}, 60000, 100, 3).verdict == Verdict::insufficient);
    CpuAlertOptions options{60000, 80, 0.75, 3};
    LAPILLI_CHECK(detect_sustained_cpu({{1,99}}, options).verdict == CpuVerdict::insufficient);
    LAPILLI_CHECK(detect_sustained_cpu({{1,99},{500,90},{999,85}}, options).verdict == CpuVerdict::insufficient);
    LAPILLI_CHECK(detect_sustained_cpu({{1,99},{15000,90},{30001,85}}, options).verdict == CpuVerdict::high);
}
