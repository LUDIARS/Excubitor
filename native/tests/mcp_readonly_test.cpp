#include "mcp/readonly.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::mcp;

LAPILLI_TEST("Stateless MCP checks admission and ownership before dispatch, refuses writes") {
    int reads = 0;
    auto read = [&](std::string_view) { ++reads; return Snapshot{200, nullptr}; };
    HttpRequest r{"POST",true,true,R"({"jsonrpc":"2.0","method":"tools/call","id":1,"params":{"name":"service.restart","arguments":{}}})"};
    LAPILLI_CHECK_EQ(http({false,true},r,read).status, 403);
    LAPILLI_CHECK_EQ(http({true,false},r,read).status, 503);
    auto reply = http({true,true},r,read);
    LAPILLI_CHECK(lapilli::json::parse(reply.body).contains("error"));
    r.method = "DELETE";
    LAPILLI_CHECK_EQ(http({true,true},r,read).status, 405);
    LAPILLI_CHECK_EQ(reads, 0);
}
