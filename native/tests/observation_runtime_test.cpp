// Domain: http-api
#include "backend/observation_read.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor;

LAPILLI_TEST("Incomplete health is unknown and completed snapshots retain sample time") {
    scanner::Snapshot snapshot;
    snapshot.services["demo"] = {false, "failed"};
    LAPILLI_CHECK(backend::cached_health(snapshot, "demo").at("state") == "unknown");
    snapshot.completed_at = 42;
    auto result = backend::cached_health(snapshot, "demo");
    LAPILLI_CHECK(result.at("state") == "down" && result.at("checked_at") == 42);
    LAPILLI_CHECK(backend::cached_health(snapshot, "other").at("state") == "unknown");
}

LAPILLI_TEST("Log read never echoes source lines") {
    log::Ring ring({"demo"});
    LAPILLI_CHECK(ring.append("demo", log::Channel::err, 123, log::summarize(log::Channel::err, "private")));
    auto response = backend::recent_summaries(ring, {}, 1);
    LAPILLI_CHECK(response.at("logs").at(0).at("line") == "[redacted]");
    LAPILLI_CHECK(response.dump().find("private") == std::string::npos);
}
