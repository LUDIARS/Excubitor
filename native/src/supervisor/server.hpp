// Domain: local-control
// server.ts: newline-delimited JSON over the local-control endpoint. Each connection's lines are
// handled in order; a line that is not JSON answers INVALID_JSON, one LocalControlRequestSchema
// refuses answers INVALID_REQUEST (zod's first message), a handler exception INTERNAL_ERROR, and
// an oversized frame FRAME_TOO_LARGE before the connection is closed. A dispatch's after_reply
// runs (on its own thread) 25 ms after its response was written, as defaultAfterReplyScheduler.
#pragma once

#include "supervisor/dispatcher.hpp"
#include "supervisor/listener.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace excubitor::supervisor {

struct ServerOptions {
    std::string endpoint;
    std::function<Dispatch(const Request&)> handler;
    /** Version 2 requests: `tell` writes one line and answers false once the client is gone. Empty: `handler` takes them too. */
    std::function<Dispatch(const Request&, const TellUnits& tell)> unit_handler;
    std::size_t max_line_bytes = 64 * 1024;
    std::chrono::milliseconds after_reply_delay{25};
    std::function<void(const std::string&)> on_error = [](const std::string&) {};
};

/** processLine: the dispatch for one received line (never throws). `write_line` takes the lines before the answer. */
Dispatch handle_line(const std::string& line, const ServerOptions& options, long long peer_pid=0, const std::function<bool(const Json&)>& write_line = {});

/** Thread-safety: thread-compatible (listen() and close() from the owner's thread; ServerOptions is called from one thread a connection). Reentrancy: never close() from an answer, it waits for that thread. */
class Server {
public:
    explicit Server(ServerOptions options);
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    ~Server();

    /** Binds the endpoint and starts accepting. Throws ListenError. */
    void listen();
    /** Stops accepting, drops the connections, waits for every thread and releases the endpoint. */
    void close();

private:
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void accept_loop();
    void serve(Stream& stream);
    void write(Stream& stream, const Dispatch& dispatch);
    bool write_line(Stream& stream, const Json& line);
    void spawn(std::function<void()> work);

    ServerOptions options_;
    std::unique_ptr<Listener> listener_;
    std::thread accept_thread_;
    std::mutex workers_mutex_;
    std::list<Worker> workers_;
    std::atomic<bool> stopping_{false};
};

} // namespace excubitor::supervisor
