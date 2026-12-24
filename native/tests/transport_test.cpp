// Domain: local-control
// exchange_line() against a one-shot server on a throwaway endpoint.
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "local_control/transport.hpp"

#include <functional>
#include <thread>

#ifdef _WIN32
#include "common/env.hpp"

#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#endif

using namespace excubitor::local_control;
using namespace std::chrono_literals;

namespace {

/** Server behaviour: receives the request line, returns what to send back (then optionally waits). */
struct Script {
    std::string reply;
    std::chrono::milliseconds hold_before_close{0};
};

std::string unique_endpoint() {
    const std::string id = lapilli::crypto::random_hex(8);
#ifdef _WIN32
    return "\\\\.\\pipe\\excubitor-native-test-" + id;
#else
    return "/tmp/excubitor-native-test-" + id + ".sock";
#endif
}

#ifdef _WIN32
class Server {
public:
    Server(const std::string& endpoint, Script script) {
        const std::wstring name = excubitor::env::widen(endpoint);
        pipe_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                 65536, 65536, 0, nullptr);
        thread_ = std::thread([this, script] {
            ConnectNamedPipe(pipe_, nullptr);
            std::string received;
            char buffer[4096];
            DWORD read = 0;
            while (received.find('\n') == std::string::npos && ReadFile(pipe_, buffer, sizeof buffer, &read, nullptr) &&
                   read > 0) {
                received.append(buffer, read);
            }
            request_ = received;
            DWORD written = 0;
            if (!script.reply.empty()) {
                WriteFile(pipe_, script.reply.data(), static_cast<DWORD>(script.reply.size()), &written, nullptr);
            }
            std::this_thread::sleep_for(script.hold_before_close);
            FlushFileBuffers(pipe_);
            DisconnectNamedPipe(pipe_);
        });
    }
    ~Server() {
        thread_.join();
        CloseHandle(pipe_);
    }
    [[nodiscard]] const std::string& request() const { return request_; }

private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::thread thread_;
    std::string request_;
};
#else
class Server {
public:
    Server(const std::string& endpoint, Script script) : path_(endpoint) {
        listener_ = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path, endpoint.c_str(), endpoint.size() + 1);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
        bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address);
        listen(listener_, 1);
        thread_ = std::thread([this, script] {
            const int client = accept(listener_, nullptr, nullptr);
            std::string received;
            char buffer[4096];
            ssize_t read = 0;
            while (received.find('\n') == std::string::npos && (read = recv(client, buffer, sizeof buffer, 0)) > 0) {
                received.append(buffer, static_cast<std::size_t>(read));
            }
            request_ = received;
            if (!script.reply.empty()) send(client, script.reply.data(), script.reply.size(), 0);
            std::this_thread::sleep_for(script.hold_before_close);
            close(client);
        });
    }
    ~Server() {
        thread_.join();
        close(listener_);
        unlink(path_.c_str());
    }
    [[nodiscard]] const std::string& request() const { return request_; }

private:
    std::string path_;
    int listener_ = -1;
    std::thread thread_;
    std::string request_;
};
#endif

std::string error_of(const std::function<void()>& action) {
    try {
        action();
        return "no error";
    } catch (const std::exception& error) {
        return error.what();
    }
}

} // namespace

LAPILLI_TEST("exchange sends one line and returns the first reply line") {
    const std::string endpoint = unique_endpoint();
    std::string reply;
    {
        Server server(endpoint, {"\n{\"ok\":true}\r\n{\"second\":1}\n", 0ms});
        reply = exchange_line({endpoint, 2000ms}, "{\"q\":1}");
        LAPILLI_CHECK_EQ(reply, std::string("{\"ok\":true}"));
    }
}

LAPILLI_TEST("a close before any line is reported as the Node client does") {
    const std::string endpoint = unique_endpoint();
    Server server(endpoint, {"{\"partial\"", 0ms});
    LAPILLI_CHECK_EQ(error_of([&] { exchange_line({endpoint, 2000ms}, "{}"); }),
                     std::string("local-control connection closed before a response was received"));
}

LAPILLI_TEST("the idle timeout fires while the server stays silent") {
    const std::string endpoint = unique_endpoint();
    Server server(endpoint, {"", 600ms});
    LAPILLI_CHECK_EQ(error_of([&] { exchange_line({endpoint, 150ms}, "{}"); }),
                     std::string("local-control request timed out after 150ms"));
}

LAPILLI_TEST("a missing endpoint is connect ENOENT <endpoint>") {
    const std::string endpoint = unique_endpoint();
    LAPILLI_CHECK_EQ(error_of([&] { exchange_line({endpoint, 500ms}, "{}"); }), "connect ENOENT " + endpoint);
}
