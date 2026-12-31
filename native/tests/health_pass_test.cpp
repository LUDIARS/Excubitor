// Domain: scanner
#include "scanner/health_pass.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::scanner;

LAPILLI_TEST("Only successful bounded JSON health can report a version") {
    const auto body = R"({"version":"1.2.3"})";
    auto result = http_result(200,"application/json",body);
    LAPILLI_CHECK(result.ok && result.reported_version == "1.2.3");
    LAPILLI_CHECK(!http_result(503,"application/json",body).reported_version);
    LAPILLI_CHECK(!http_result(200,"text/plain",body).reported_version);
    LAPILLI_CHECK(!http_result(200,"application/json",body + std::string(16384,' ')).reported_version);
    LAPILLI_CHECK(reconcile_status("1.2.3", result.reported_version) == "match");
    LAPILLI_CHECK(reconcile_status("2.0.0", result.reported_version) == "mismatch");
    LAPILLI_CHECK(reconcile_status({}, result.reported_version) == "unknown");
}
