// Domain: local-control
#include "lapilli/test/check.hpp"
#include "local_control/framer.hpp"

using excubitor::local_control::LineTooLongError;
using excubitor::local_control::NewlineJsonFramer;

LAPILLI_TEST("framer splits lines, drops CR and empty lines, keeps the remainder") {
    NewlineJsonFramer framer;
    auto first = framer.push("{\"a\":1}\r\n\n{\"b\"");
    LAPILLI_CHECK_EQ(first.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(first[0], std::string("{\"a\":1}"));
    auto second = framer.push(":2}\n");
    LAPILLI_CHECK_EQ(second.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(second[0], std::string("{\"b\":2}"));
}

LAPILLI_TEST("framer refuses a line or a remainder over the limit") {
    NewlineJsonFramer framer(4);
    LAPILLI_CHECK_THROWS_AS(framer.push("12345\n"), LineTooLongError);
    NewlineJsonFramer pending(4);
    LAPILLI_CHECK_THROWS_AS(pending.push("12345"), LineTooLongError);
    NewlineJsonFramer exact(4);
    LAPILLI_CHECK_EQ(exact.push("1234\n").size(), std::size_t{1});
}

LAPILLI_TEST("framer error message matches the Node client") {
    try {
        NewlineJsonFramer framer(65536);
        framer.push(std::string(65537, 'x'));
        LAPILLI_CHECK(false);
    } catch (const LineTooLongError& error) {
        LAPILLI_CHECK_EQ(std::string(error.what()), std::string("local-control frame exceeds 65536 bytes"));
    }
}
