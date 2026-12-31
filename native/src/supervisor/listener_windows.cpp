// Domain: local-control
// Named-pipe listener. Like libuv's uv_pipe_bind the first instance is created with
// FILE_FLAG_FIRST_PIPE_INSTANCE (a second owner gets EADDRINUSE) and the default security
// descriptor (the creator's account and SYSTEM); remote clients are also refused. A spare
// instance is created before a connected one is handed over, so the name stays owned.
#ifdef _WIN32
#include "supervisor/listener.hpp"

#include "common/env.hpp"
#include "common/errno_name.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>

namespace excubitor::supervisor {
namespace {

constexpr DWORD kBufferBytes = 64 * 1024;

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = nullptr;
    }
    [[nodiscard]] HANDLE get() const { return handle_; }
    [[nodiscard]] bool valid() const { return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE handle_;
};

Handle manual_event() {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event.valid()) throw ListenError("EIO", "local-control: CreateEvent failed");
    return event;
}

/** Waits for the overlapped operation or the stop event. False when stopped (the I/O is cancelled). */
bool wait_io(HANDLE file, OVERLAPPED& overlapped, HANDLE stop) {
    const HANDLE events[2] = {overlapped.hEvent, stop};
    const DWORD which = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (which == WAIT_OBJECT_0) return true;
    CancelIoEx(file, &overlapped);
    DWORD ignored = 0;
    GetOverlappedResult(file, &overlapped, &ignored, TRUE);
    return false;
}

class PipeStream final : public Stream {
public:
    PipeStream(Handle pipe, HANDLE stop) : pipe_(std::move(pipe)), stop_(stop), event_(manual_event()) {}

    long long peer_pid() const override {
        ULONG pid=0;
        return GetNamedPipeClientProcessId(pipe_.get(),&pid) ? pid : 0;
    }
    std::optional<std::string> read_some() override {
        char buffer[16384];
        DWORD read = 0;
        if (!transfer(true, buffer, sizeof buffer, read) || read == 0) return std::nullopt;
        return std::string(buffer, read);
    }

    bool write_all(std::string_view data) override {
        while (!data.empty()) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
            if (!transfer(false, const_cast<char*>(data.data()), chunk, written)) return false;
            data.remove_prefix(written);
        }
        return true;
    }

private:
    bool transfer(bool reading, char* buffer, DWORD size, DWORD& transferred) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = event_.get();
        ResetEvent(event_.get());
        const BOOL done = reading ? ReadFile(pipe_.get(), buffer, size, &transferred, &overlapped)
                                  : WriteFile(pipe_.get(), buffer, size, &transferred, &overlapped);
        if (done) return true;
        const DWORD error = GetLastError();
        if (error == ERROR_MORE_DATA) return true;
        if (error != ERROR_IO_PENDING) return false;
        if (!wait_io(pipe_.get(), overlapped, stop_)) return false;
        if (GetOverlappedResult(pipe_.get(), &overlapped, &transferred, FALSE)) return true;
        return GetLastError() == ERROR_MORE_DATA;
    }

    Handle pipe_;
    HANDLE stop_;
    Handle event_;
};

class PipeListener final : public Listener {
public:
    explicit PipeListener(const std::string& endpoint)
        : endpoint_(endpoint), name_(env::widen(endpoint)), stop_(manual_event()), connect_event_(manual_event()) {
        spare_ = create_instance(true);
    }

    std::unique_ptr<Stream> accept() override {
        while (!stopped_) {
            OVERLAPPED overlapped{};
            overlapped.hEvent = connect_event_.get();
            ResetEvent(connect_event_.get());
            bool connected = ConnectNamedPipe(spare_.get(), &overlapped) != FALSE;
            if (!connected) {
                const DWORD error = GetLastError();
                if (error == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (error == ERROR_IO_PENDING) {
                    if (!wait_io(spare_.get(), overlapped, stop_.get())) return nullptr;
                    DWORD ignored = 0;
                    connected = GetOverlappedResult(spare_.get(), &overlapped, &ignored, FALSE) != FALSE;
                } else if (error == ERROR_NO_DATA) {
                    // The client connected and already left: recycle the instance.
                    DisconnectNamedPipe(spare_.get());
                    continue;
                } else {
                    throw ListenError(errors::win32_error_name(error),
                                      "ConnectNamedPipe " + errors::win32_error_name(error) + " " + endpoint_);
                }
            }
            if (!connected) {
                DisconnectNamedPipe(spare_.get());
                continue;
            }
            // Keep the name owned: the next instance exists before this one is handed over.
            Handle client = std::move(spare_);
            spare_ = create_instance(false);
            return std::make_unique<PipeStream>(std::move(client), stop_.get());
        }
        return nullptr;
    }

    void stop() override {
        stopped_ = true;
        SetEvent(stop_.get());
    }

    void release() override { spare_.reset(); }

private:
    Handle create_instance(bool first) {
        DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
        if (first) open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
        Handle pipe(CreateNamedPipeW(name_.c_str(), open_mode,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                     PIPE_UNLIMITED_INSTANCES, kBufferBytes, kBufferBytes, 0, nullptr));
        if (pipe.valid()) return pipe;
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED || error == ERROR_PIPE_BUSY) {
            throw ListenError("EADDRINUSE", "listen EADDRINUSE: address already in use " + endpoint_);
        }
        const std::string code = errors::win32_error_name(error);
        throw ListenError(code, "listen " + code + " " + endpoint_);
    }

    std::string endpoint_;
    std::wstring name_;
    Handle stop_;
    Handle connect_event_;
    Handle spare_;
    std::atomic<bool> stopped_{false};
};

} // namespace

std::unique_ptr<Listener> listen_endpoint(const std::string& endpoint) {
    return std::make_unique<PipeListener>(endpoint);
}

} // namespace excubitor::supervisor
#endif
