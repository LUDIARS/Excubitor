// Domain: local-control
// Named-pipe client with overlapped I/O, so every wait can honour the idle timeout.
// Connecting follows libuv: a busy pipe is waited for (WaitNamedPipe, 30 s at most).
#ifdef _WIN32
#include "local_control/connection.hpp"

#include "common/env.hpp"
#include "common/errno_name.hpp"
#include "local_control/transport.hpp"

#include <windows.h>

#include <algorithm>

namespace excubitor::local_control {
namespace {

using std::chrono::milliseconds;

class Handle {
public:
    explicit Handle(HANDLE handle = INVALID_HANDLE_VALUE) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) CloseHandle(handle_);
    }
    [[nodiscard]] HANDLE get() const { return handle_; }

private:
    HANDLE handle_;
};

DWORD wait_millis(std::optional<milliseconds> timeout) {
    if (!timeout) return INFINITE;
    return static_cast<DWORD>(std::clamp<long long>(timeout->count(), 0, 0x7FFFFFFF));
}

class PipeConnection final : public Connection {
public:
    explicit PipeConnection(HANDLE pipe) : pipe_(pipe), event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        if (event_.get() == nullptr) throw TransportError("local-control: CreateEvent failed");
    }

    void write_all(std::string_view data, std::optional<milliseconds> timeout) override {
        while (!data.empty()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
            const DWORD written = transfer(false, const_cast<char*>(data.data()), chunk, timeout, "write");
            data.remove_prefix(written);
        }
    }

    std::optional<std::string> read_some(std::optional<milliseconds> timeout) override {
        char buffer[16384];
        try {
            const DWORD read = transfer(true, buffer, sizeof buffer, timeout, "read");
            return std::string(buffer, read);
        } catch (const PeerClosed&) {
            return std::nullopt;
        }
    }

private:
    struct PeerClosed {};

    DWORD transfer(bool reading, char* buffer, DWORD size, std::optional<milliseconds> timeout, const char* syscall) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = event_.get();
        ResetEvent(event_.get());
        DWORD transferred = 0;
        const BOOL done = reading ? ReadFile(pipe_.get(), buffer, size, &transferred, &overlapped)
                                  : WriteFile(pipe_.get(), buffer, size, &transferred, &overlapped);
        if (!done) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING && error != ERROR_MORE_DATA) fail(error, reading, syscall);
            if (error == ERROR_IO_PENDING) {
                if (WaitForSingleObject(event_.get(), wait_millis(timeout)) == WAIT_TIMEOUT) {
                    CancelIoEx(pipe_.get(), &overlapped);
                    // It may have finished just before the cancel: what it read is not to be lost.
                    if (GetOverlappedResult(pipe_.get(), &overlapped, &transferred, TRUE) && transferred > 0) return transferred;
                    throw IdleTimeout{};
                }
            }
            if (!GetOverlappedResult(pipe_.get(), &overlapped, &transferred, FALSE)) {
                const DWORD result_error = GetLastError();
                if (result_error != ERROR_MORE_DATA) fail(result_error, reading, syscall);
            }
        }
        if (reading && transferred == 0) throw PeerClosed{};
        return transferred;
    }

    [[noreturn]] void fail(DWORD error, bool reading, const char* syscall) {
        if (reading && (error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED)) throw PeerClosed{};
        throw TransportError(std::string(syscall) + " " + errors::win32_error_name(error));
    }

    Handle pipe_;
    Handle event_;
};

} // namespace

std::unique_ptr<Connection> connect_endpoint(const std::string& endpoint, std::optional<milliseconds> timeout) {
    const std::wstring name = env::widen(endpoint);
    const auto deadline = timeout ? std::optional(std::chrono::steady_clock::now() + *timeout) : std::nullopt;
    bool waited = false;
    while (true) {
        HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) return std::make_unique<PipeConnection>(pipe);
        const DWORD error = GetLastError();
        if (error != ERROR_PIPE_BUSY || waited) {
            throw TransportError("connect " + errors::win32_error_name(error) + " " + endpoint);
        }
        DWORD wait = 30000;
        if (deadline) {
            const auto left = std::chrono::duration_cast<milliseconds>(*deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) throw IdleTimeout{};
            wait = std::min<DWORD>(wait, static_cast<DWORD>(left.count()));
        }
        if (!WaitNamedPipeW(name.c_str(), wait)) {
            if (deadline && std::chrono::steady_clock::now() >= *deadline) throw IdleTimeout{};
        }
        waited = true;
    }
}

} // namespace excubitor::local_control
#endif
