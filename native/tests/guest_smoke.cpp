// Domain: test-environment
#include <lapilli/http/client.hpp>
#include <charconv>
#include <string_view>

// An explicit private test port only. Never follow a redirect to a second host.
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string_view arg(argv[1]);
    unsigned short port{};
    auto [end,err] = std::from_chars(arg.data(),arg.data()+arg.size(),port);
    if (err != std::errc{} || end != arg.data()+arg.size() || !port || port == EXCUBITOR_OWNER_DENY_PORT) return 2;
    try {
        lapilli::http::ClientRequest request;
        request.url = "http://127.0.0.1:" + std::to_string(port) + "/health";
        request.timeout = std::chrono::seconds(3);
        auto reply = lapilli::http::fetch(request);
        return reply.status == 200 && reply.json().at("service") == "excubitor" && reply.json().at("ok") == true ? 0 : 1;
    } catch (...) { return 1; }
}
