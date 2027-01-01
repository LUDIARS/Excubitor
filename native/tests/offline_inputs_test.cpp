// Domain: test-environment
#include "federation/listen_config.hpp"
#include "dnsfilter/domain_rules.hpp"
#include "dnsfilter/endpoint.hpp"
#include "support/test_support.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor;

LAPILLI_TEST("Offline inputs reject ambiguous endpoints and invalid networks") {
    LAPILLI_CHECK(dnsfilter::normalize("EXAMPLE.com.") == "example.com");
    LAPILLI_CHECK(!dnsfilter::normalize("bad..example"));
    LAPILLI_CHECK(dnsfilter::parse_endpoint("127.0.0.1:53").value().port == 53);
    LAPILLI_CHECK(!dnsfilter::parse_endpoint("127.0.0.1:65536"));
    test::FakeEnv env;
    const auto off = federation::read_listen_config(env, std::nullopt);
    LAPILLI_CHECK(off.addresses.empty() && !off.error);
    env.set("EXCUBITOR_FEDERATION_LISTEN", "127.0.0.1");
    env.set("EXCUBITOR_FEDERATION_ALLOW_CIDRS", "127.0.0.1/33");
    const auto invalid = federation::read_listen_config(env, 1234);
    LAPILLI_CHECK(invalid.addresses.empty() && invalid.error);
}
