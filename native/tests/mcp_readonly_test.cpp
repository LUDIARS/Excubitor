// Domain: mcp-server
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
    constexpr std::string_view prefix = "event: message\ndata: ";
    LAPILLI_CHECK(reply.status == 200 && reply.type == "text/event-stream");
    LAPILLI_CHECK(reply.body.starts_with(prefix) && reply.body.ends_with("\n\n"));
    auto message = lapilli::json::parse(reply.body.substr(prefix.size()));
    LAPILLI_CHECK(message.at("id") == 1 && message.at("error").at("code") == -32602);
    r.method = "DELETE";
    LAPILLI_CHECK_EQ(http({true,true},r,read).status, 405);
    LAPILLI_CHECK_EQ(reads, 0);
}
