// Domain: logging
#include "log/observation.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::log;

LAPILLI_TEST("Tail checkpoints only complete lines for the current generation") {
    Tail tail(Channel::err);
    int lines = 0;
    auto sink = [&](Summary s) { ++lines; return s.event == Event::redacted; };
    LAPILLI_CHECK_EQ(tail.begin(1, 0), 0u);
    LAPILLI_CHECK(tail.feed(1, 0, "private", sink));
    LAPILLI_CHECK_EQ(tail.checkpoint().committed, 0u);
    LAPILLI_CHECK(tail.feed(1, 7, " data\n", sink));
    LAPILLI_CHECK_EQ(tail.checkpoint().committed, 13u);
    tail.begin(2, 0);
    LAPILLI_CHECK(!tail.feed(1, 13, "old\n", sink));
    LAPILLI_CHECK_EQ(lines, 1);
}

LAPILLI_TEST("Ring enforces registration, per-service and global limits") {
    Ring ring({"one","two"}, 2, 3);
    auto entry = summarize(Channel::out, "private");
    LAPILLI_CHECK(!ring.append("unknown", Channel::out, 0, entry));
    for (int i=1; i<=5; ++i) LAPILLI_CHECK(ring.append(i<4?"one":"two", Channel::out, i, entry));
    LAPILLI_CHECK_EQ(ring.recent({}, 20).size(), 3u);
    auto one = ring.recent({}, 20, "one");
    LAPILLI_CHECK_EQ(one.size(), 2u);
    LAPILLI_CHECK(one.front().time_ms == 3 && one.back().time_ms == 2);
    Filter filter;
    filter.codes = {"one"};
    LAPILLI_CHECK_EQ(ring.recent(filter, 20).size(), 1u);
}
