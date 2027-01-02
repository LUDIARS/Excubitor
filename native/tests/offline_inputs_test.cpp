// Domain: test-environment
#include "federation/listen_config.hpp"
#include "dnsfilter/domain_rules.hpp"
#include "dnsfilter/endpoint.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor;

LAPILLI_TEST("Offline inputs reject ambiguous endpoints and invalid networks") {
    LAPILLI_CHECK(dnsfilter::normalize("EXAMPLE.com.") == "example.com");
    LAPILLI_CHECK(!dnsfilter::normalize("bad..example"));
    LAPILLI_CHECK(dnsfilter::parse_endpoint("127.0.0.1:53").value().port == 53);
    LAPILLI_CHECK(!dnsfilter::parse_endpoint("127.0.0.1:65536"));
    using State = federation::Config::State;
    LAPILLI_CHECK(federation::parse_listen("","",{}).state == State::off);
    LAPILLI_CHECK(federation::parse_listen("127.0.0.1","127.0.0.1/33",1234).state == State::invalid);
}
