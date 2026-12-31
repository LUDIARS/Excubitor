// Domain: http-api
#include "backend/access_jwt.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::backend;

LAPILLI_TEST("Malformed and unsupported assertions fail before key lookup") {
    lapilli::Json config{{"teamDomain","demo.cloudflareaccess.com"},{"audience",std::string(64,'a')}};
    auto issuer = access_issuer(config).value();
    int fetches = 0;
    auto keys = cached_access_keys(issuer, [&] { ++fetches; return lapilli::Json::object(); });
    LAPILLI_CHECK(std::get<AccessError>(verify_access("none", config, keys)) == AccessError::malformed);
    LAPILLI_CHECK(std::get<AccessError>(verify_access("eyJhbGciOiJub25lIn0.e30.AA", config, keys)) == AccessError::unsupported_alg);
    LAPILLI_CHECK(!keys("https://other.cloudflareaccess.com","kid"));
    LAPILLI_CHECK_EQ(fetches, 0);
    LAPILLI_CHECK(!keys(issuer,"kid"));
    LAPILLI_CHECK(!keys(issuer,"kid"));
    LAPILLI_CHECK_EQ(fetches, 1);
    config["teamDomain"] = "demo.cloudflareaccess.com.invalid";
    LAPILLI_CHECK(!access_issuer(config));
}
