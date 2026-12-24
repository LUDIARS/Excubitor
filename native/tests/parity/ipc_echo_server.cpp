// Domain: local-control
// Test-only: the C++ local-control server with an echo handler, for supervisor-ipc-parity.mjs.
// A service request answers its service-status (stopped), an Excubitor request a bare completion.
// Prints "listening" once bound and exits when stdin closes.
#include "supervisor/response.hpp"
#include "supervisor/server.hpp"

#include <iostream>
#include <string>

namespace sv = excubitor::supervisor;

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: excubitor-ipc-echo <endpoint>\n";
        return 2;
    }
    sv::ServerOptions options;
    options.endpoint = argv[1];
    options.handler = [](const sv::Request& request) -> sv::Dispatch {
        if (!request.is_service()) {
            sv::Json response = sv::completed_response(request.operation_id, nullptr);
            response.erase("payload");
            return {response, {}};
        }
        sv::Json payload = sv::Json::object();
        payload["kind"] = "service-status";
        payload["code"] = request.code;
        payload["runtime"] = "node";
        payload["state"] = "stopped";
        payload["running"] = false;
        payload["pid"] = nullptr;
        return {sv::completed_response(request.operation_id, payload), {}};
    };
    sv::Server server(options);
    try {
        server.listen();
    } catch (const sv::ListenError& error) {
        std::cerr << error.code() << " " << error.what() << "\n";
        return 1;
    }
    std::cout << "listening" << std::endl;
    std::string ignored;
    while (std::getline(std::cin, ignored)) {
    }
    server.close();
    return 0;
}
