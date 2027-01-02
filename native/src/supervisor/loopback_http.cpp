// Domain: local-control
#include <lapilli/url.hpp>
#include "supervisor/loopback_http.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace excubitor::supervisor {
namespace {

using Clock = std::chrono::steady_clock;

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
void close_socket(Socket socket) { closesocket(socket); }
bool ensure_winsock() {
    static std::once_flag once;
    static bool ready = false;
    std::call_once(once, [] {
        WSADATA data;
        ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    });
    return ready;
}
#else
using Socket = int;
constexpr Socket kInvalidSocket = -1;
void close_socket(Socket socket) { ::close(socket); }
bool ensure_winsock() { return true; }
#endif

class SocketGuard {
public:
    explicit SocketGuard(Socket socket) : socket_(socket) {}
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    ~SocketGuard() {
        if (socket_ != kInvalidSocket) close_socket(socket_);
    }
    [[nodiscard]] Socket get() const { return socket_; }

private:
    Socket socket_;
};

int remaining_ms(Clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return left <= 0 ? 0 : static_cast<int>(left > 1000000 ? 1000000 : left);
}

/** Waits until the socket is readable (or writable); false at the deadline. */
bool wait_socket(Socket socket, bool for_write, Clock::time_point deadline) {
    const int timeout = remaining_ms(deadline);
    if (timeout <= 0) return false;
#ifdef _WIN32
    WSAPOLLFD entry{};
    entry.fd = socket;
    entry.events = for_write ? POLLWRNORM : POLLRDNORM;
    return WSAPoll(&entry, 1, timeout) > 0;
#else
    pollfd entry{};
    entry.fd = socket;
    entry.events = for_write ? POLLOUT : POLLIN;
    int ready = 0;
    do {
        ready = ::poll(&entry, 1, timeout);
    } while (ready < 0 && errno == EINTR);
    return ready > 0;
#endif
}

bool set_non_blocking(Socket socket) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(socket, FIONBIO, &on) == 0;
#else
    const int flags = fcntl(socket, F_GETFL, 0);
    return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool connect_error(Socket socket) {
    int error = 0;
#ifdef _WIN32
    int length = sizeof(error);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes the option as char* (§C2.5)
    if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0) return true;
#else
    socklen_t length = sizeof(error);
    if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) != 0) return true;
#endif
    return error != 0;
}

bool would_block() {
#ifdef _WIN32
    const int error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
    return errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR;
#endif
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trim(const std::string& text) {
    const char* space = " \t";
    const std::size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

enum class Parse { complete, incomplete, malformed };

Parse fail(std::string* why, const char* message, Parse kind = Parse::malformed) {
    if (why != nullptr) *why = message;
    return kind;
}

bool parse_size(const std::string& text, int base, std::size_t& out) {
    if (text.empty()) return false;
    std::size_t value = 0;
    for (const char c : text) {
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        if (digit < 0) return false;
        if (value > (static_cast<std::size_t>(-1) - static_cast<std::size_t>(digit)) / static_cast<std::size_t>(base)) return false;
        value = value * static_cast<std::size_t>(base) + static_cast<std::size_t>(digit);
    }
    out = value;
    return true;
}

/** The chunked body starting at `at`; incomplete until the last chunk and its trailer arrived. */
Parse dechunk(const std::string& raw, std::size_t at, std::size_t max_body, std::string& body, std::string* why) {
    while (true) {
        const std::size_t line_end = raw.find("\r\n", at);
        if (line_end == std::string::npos) return fail(why, "incomplete", Parse::incomplete);
        std::string size_text = raw.substr(at, line_end - at);
        const std::size_t extension = size_text.find(';');
        if (extension != std::string::npos) size_text.resize(extension);
        std::size_t size = 0;
        if (!parse_size(trim(size_text), 16, size)) return fail(why, "malformed chunk size");
        at = line_end + 2;
        if (size == 0) {
            // Trailer fields end with an empty line.
            while (true) {
                const std::size_t end = raw.find("\r\n", at);
                if (end == std::string::npos) return fail(why, "incomplete", Parse::incomplete);
                if (end == at) return Parse::complete;
                at = end + 2;
            }
        }
        if (body.size() + size > max_body) return fail(why, "response body too large");
        if (raw.size() < at + size + 2) return fail(why, "incomplete", Parse::incomplete);
        body.append(raw, at, size);
        if (raw.compare(at + size, 2, "\r\n") != 0) return fail(why, "malformed chunk");
        at += size + 2;
    }
}

Parse parse(const std::string& raw, std::size_t max_body, bool at_eof, LoopbackResponse& out, std::string* why) {
    const std::size_t head_end = raw.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        return raw.size() > (64u << 10) ? fail(why, "response head too large") : fail(why, "incomplete", Parse::incomplete);
    }
    const std::string head = raw.substr(0, head_end);
    const std::size_t status_end = head.find("\r\n");
    const std::string status_line = head.substr(0, status_end);
    if (status_line.rfind("HTTP/1.", 0) != 0 || status_line.size() < 12 || status_line[8] != ' ') {
        return fail(why, "malformed status line");
    }
    std::size_t status = 0;
    if (!parse_size(status_line.substr(9, 3), 10, status) || status < 100 || status > 999) return fail(why, "malformed status line");
    out.status = static_cast<int>(status);

    std::optional<std::size_t> content_length;
    bool chunked = false;
    std::size_t at = status_end == std::string::npos ? head.size() : status_end + 2;
    while (at < head.size()) {
        std::size_t end = head.find("\r\n", at);
        if (end == std::string::npos) end = head.size();
        const std::string line = head.substr(at, end - at);
        at = end + 2;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) return fail(why, "malformed header");
        const std::string name = lower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));
        if (name == "content-length") {
            std::size_t length = 0;
            if (!parse_size(value, 10, length)) return fail(why, "malformed content-length");
            content_length = length;
        } else if (name == "transfer-encoding") {
            chunked = lower(value).find("chunked") != std::string::npos;
        }
    }

    const std::size_t body_start = head_end + 4;
    out.body.clear();
    if (chunked) return dechunk(raw, body_start, max_body, out.body, why);
    if (content_length) {
        if (*content_length > max_body) return fail(why, "response body too large");
        if (raw.size() - body_start < *content_length) return fail(why, "incomplete", Parse::incomplete);
        out.body = raw.substr(body_start, *content_length);
        return Parse::complete;
    }
    if (raw.size() - body_start > max_body) return fail(why, "response body too large");
    if (!at_eof) return fail(why, "incomplete", Parse::incomplete);
    out.body = raw.substr(body_start);
    return Parse::complete;
}

} // namespace

std::optional<LoopbackResponse> parse_http_response(const std::string& raw, std::size_t max_body, std::string* why) {
    LoopbackResponse out;
    return parse(raw, max_body, true, out, why) == Parse::complete ? std::optional<LoopbackResponse>(out) : std::nullopt;
}

HttpProgress read_http_response(const std::string& raw, std::size_t max_body, bool at_eof, LoopbackResponse& out,
                                std::string* why) {
    switch (parse(raw, max_body, at_eof, out, why)) {
        case Parse::complete: return HttpProgress::complete;
        case Parse::incomplete: return HttpProgress::incomplete;
        case Parse::malformed: break;
    }
    return HttpProgress::malformed;
}

bool loopback_tcp_connect(int port, std::chrono::milliseconds timeout) {
    if (port <= 0 || port > 65535 || !ensure_winsock()) return false;
    const Clock::time_point deadline = Clock::now() + timeout;
    const SocketGuard socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (socket.get() == kInvalidSocket || !set_non_blocking(socket.get())) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
    if (::connect(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) return true;
    return would_block() && wait_socket(socket.get(), true, deadline) && !connect_error(socket.get());
}

std::optional<LoopbackResponse> loopback_get(int port, const std::string& path, std::chrono::milliseconds timeout,
                                             LoopbackFailure* failure, std::size_t max_body) {
    return loopback_request(port, "GET", path, {}, timeout, failure, max_body);
}

std::optional<LoopbackResponse> loopback_request(int port, const std::string& method, const std::string& path,
                                                 const std::vector<std::pair<std::string, std::string>>& headers,
                                                 std::chrono::milliseconds timeout, LoopbackFailure* failure,
                                                 std::size_t max_body, const std::string& body) {
    const auto failed = [failure](const std::string& message) -> std::optional<LoopbackResponse> {
        if (failure != nullptr) failure->message = message;
        return std::nullopt;
    };
    if (port <= 0 || port > 65535) return failed("invalid port");
    if (!ensure_winsock()) return failed("socket startup failed");
    const Clock::time_point deadline = Clock::now() + timeout;

    const SocketGuard socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (socket.get() == kInvalidSocket || !set_non_blocking(socket.get())) return failed("socket failed");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
    if (::connect(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        if (!would_block()) return failed("connect ECONNREFUSED 127.0.0.1:" + std::to_string(port));
        if (!wait_socket(socket.get(), true, deadline)) return failed("The operation was aborted due to timeout");
        if (connect_error(socket.get())) return failed("connect ECONNREFUSED 127.0.0.1:" + std::to_string(port));
    }

    const auto digits=std::to_string(port);
    const auto suffix=digits==lapilli::url::default_port("http:")?std::string{}:":"+digits;
    std::string request = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1" + suffix +
                          "\r\nAccept: application/json\r\nConnection: close\r\nUser-Agent: excubitor-supervisor\r\n";
    for (const auto& [name, value] : headers) request += name + ": " + value + "\r\n";
    const bool with_body = method != "GET" && method != "HEAD";
    if (with_body) request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    request += "\r\n";
    if (with_body) request += body;
    std::size_t sent = 0;
    while (sent < request.size()) {
#ifdef MSG_NOSIGNAL
        constexpr int kSendFlags = MSG_NOSIGNAL;
#else
        constexpr int kSendFlags = 0;
#endif
        const auto written = ::send(socket.get(), request.data() + sent, static_cast<int>(std::min<std::size_t>(request.size() - sent, 1u << 20)), kSendFlags);
        if (written > 0) {
            sent += static_cast<std::size_t>(written);
            continue;
        }
        if (!would_block() || !wait_socket(socket.get(), true, deadline)) return failed("request write failed");
    }

    std::string raw;
    char buffer[16384];
    LoopbackResponse response;
    std::string why;
    while (true) {
        if (!wait_socket(socket.get(), false, deadline)) return failed("The operation was aborted due to timeout");
        const auto received = ::recv(socket.get(), buffer, static_cast<int>(sizeof(buffer)), 0);
        if (received < 0) {
            if (would_block()) continue;
            return failed("response read failed");
        }
        if (received == 0) break;
        raw.append(buffer, static_cast<std::size_t>(received));
        const Parse state = parse(raw, max_body, false, response, &why);
        if (state == Parse::complete) return response;
        if (state == Parse::malformed) return failed(why);
    }
    const Parse state = parse(raw, max_body, true, response, &why);
    if (state == Parse::complete) return response;
    return failed(state == Parse::incomplete ? "response ended early" : why);
}

} // namespace excubitor::supervisor
