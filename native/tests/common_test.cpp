// Domain: shared-primitives
// Expected values recorded from Node v22 (localeCompare with the ja-JP default collator,
// path.win32 / path.posix, Buffer.from(..., 'base64')).
#include "common/js_object.hpp"
#include "common/node_base64.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"

#include <lapilli/test/check.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace excubitor;

LAPILLI_TEST("locale_compare sorts like String#localeCompare") {
    std::vector<std::string> items{"a-b", "ab", "a_b", "A", "a", "B", "b", "a/b", "a.b", "a1", "aB", "Ab", "x:y", "Z", "z"};
    std::stable_sort(items.begin(), items.end(), js::LocaleLess{});
    const std::vector<std::string> expected{"a", "A", "a_b", "a-b", "a.b", "a/b", "a1", "ab", "aB", "Ab", "b", "B", "x:y", "z", "Z"};
    LAPILLI_CHECK(items == expected);
    LAPILLI_CHECK_EQ(js::locale_compare("a", "a"), 0);
    // '-' sorts before '/', so "actio-web/" comes first.
    LAPILLI_CHECK_EQ(js::locale_compare("D:/LUDIARS/Actio/x", "D:/LUDIARS/actio-web/x"), 1);
}

LAPILLI_TEST("locale_compare orders ASCII punctuation, digits and letters") {
    const std::string order = " _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$0123456789aAbBzZ";
    for (std::size_t i = 0; i + 1 < order.size(); ++i) {
        LAPILLI_CHECK_EQ(js::locale_compare(std::string(1, order[i]), std::string(1, order[i + 1])), -1);
    }
}

LAPILLI_TEST("order_keys puts array indices first, ascending") {
    auto value = lapilli::json::parse(R"({"b":2,"10":"y","a":{"2":1,"x":0,"1":2},"1":"x","01":"z","4294967295":"big"})");
    js::order_keys(value);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(value),
                     std::string(R"({"1":"x","10":"y","b":2,"a":{"1":2,"2":1,"x":0},"01":"z","4294967295":"big"})"));
    LAPILLI_CHECK(js::is_array_index("0"));
    LAPILLI_CHECK(js::is_array_index("4294967294"));
    LAPILLI_CHECK(!js::is_array_index("4294967295"));
    LAPILLI_CHECK(!js::is_array_index("-1"));
    LAPILLI_CHECK(!js::is_array_index(""));
}

LAPILLI_TEST("dirname follows path.win32 and path.posix") {
    LAPILLI_CHECK_EQ(node_path::win32_dirname("D:/LUDIARS/logs/actio"), std::string("D:/LUDIARS/logs"));
    LAPILLI_CHECK_EQ(node_path::win32_dirname("D:\\LUDIARS\\Excubitor\\"), std::string("D:\\LUDIARS"));
    LAPILLI_CHECK_EQ(node_path::win32_dirname("D:/x"), std::string("D:/"));
    LAPILLI_CHECK_EQ(node_path::win32_dirname("D:/"), std::string("D:/"));
    LAPILLI_CHECK_EQ(node_path::win32_dirname("file"), std::string("."));
    LAPILLI_CHECK_EQ(node_path::posix_dirname("/srv/logs/actio"), std::string("/srv/logs"));
    LAPILLI_CHECK_EQ(node_path::posix_dirname("/srv"), std::string("/"));
    LAPILLI_CHECK_EQ(node_path::posix_dirname("srv"), std::string("."));
    LAPILLI_CHECK_EQ(node_path::forward_slashes("D:\\LUDIARS\\"), std::string("D:/LUDIARS"));
}

LAPILLI_TEST("node_base64 decodes like Buffer.from(text, 'base64')") {
    LAPILLI_CHECK_EQ(node_base64::decode("aGVsbG8="), std::string("hello"));
    LAPILLI_CHECK_EQ(node_base64::decode("aGVsbG8"), std::string("hello"));
    LAPILLI_CHECK_EQ(node_base64::decode(" aGVs\nbG8= "), std::string("hello"));
    LAPILLI_CHECK_EQ(node_base64::decode("-_8"), std::string("\xfb\xff"));
    LAPILLI_CHECK_EQ(node_base64::decode("+/8="), std::string("\xfb\xff"));
    LAPILLI_CHECK_EQ(node_base64::decode("aGk=aGk="), std::string("hi"));
    LAPILLI_CHECK_EQ(node_base64::decode(""), std::string());
}

LAPILLI_TEST("parse_integer takes the whole text or nothing") {
    LAPILLI_CHECK(parse_integer<int>("17332") == 17332);
    LAPILLI_CHECK(parse_integer<int>("007") == 7);
    LAPILLI_CHECK(parse_integer<int>("-5") == -5);
    LAPILLI_CHECK(parse_integer<unsigned long>("ff", 16) == 255UL);
    LAPILLI_CHECK(parse_integer<long long>("9223372036854775807") == 9223372036854775807LL);
    for (const char* text : {"", " 1", "1 ", "+1", "0x10", "12a", "1.5", "-"}) LAPILLI_CHECK(parse_integer<int>(text) == std::nullopt);
    LAPILLI_CHECK(parse_integer<std::uint8_t>("256") == std::nullopt);
    LAPILLI_CHECK(parse_integer<unsigned>("-1") == std::nullopt);
}

LAPILLI_TEST("require_integer throws for what parse_integer refuses") {
    LAPILLI_CHECK_EQ(require_integer<int>("42"), 42);
    bool refused = false;
    try {
        static_cast<void>(require_integer<int>("99999999999"));
    } catch (const std::out_of_range&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
}
