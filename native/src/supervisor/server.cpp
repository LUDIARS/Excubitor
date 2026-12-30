// Domain: local-control
#include "supervisor/server.hpp"

#include "local_control/framer.hpp"
#include "supervisor/response.hpp"

#include <exception>

namespace excubitor::supervisor {
namespace {

std::string message_of(std::exception_ptr error) {
    try {
        std::rethrow_exception(std::move(error));
    } catch (const std::exception& caught) {
        return caught.what();
    } catch (...) {
        return "unknown error";
    }
}

} // namespace

Dispatch handle_line(const std::string& line, const ServerOptions& options, long long peer_pid, const std::function<bool(const Json&)>& write_line) {
    const std::optional<Json> value = lapilli::json::try_parse(line);
    if (!value) return {failed_response("invalid", "INVALID_JSON", "request is not valid JSON"), {}};
    auto parsed = parse_request(*value);
    if (auto* message = std::get_if<std::string>(&parsed)) {
        return {failed_response(read_operation_id(*value), "INVALID_REQUEST", *message), {}};
    }
    auto& request = std::get<Request>(parsed);
    request.peer_pid=peer_pid;
    Dispatch answer;
    try {
        if (request.version != kUnitProtocolVersion || !options.unit_handler) {
            answer = options.handler(request);
        } else {
            answer = options.unit_handler(request, [&](const Json& units) {
                return !write_line || write_line(units_line(request.operation_id, units));
            });
        }
    } catch (...) {
        const std::string message = message_of(std::current_exception());
        options.on_error(message);
        answer = {failed_response(request.operation_id, "INTERNAL_ERROR", message), {}};
    }
    answer.response["protocol_version"] = request.version;
    return answer;
}

Server::Server(ServerOptions options) : options_(std::move(options)) {}

Server::~Server() { close(); }

void Server::listen() {
    listener_ = listen_endpoint(options_.endpoint);
    stopping_ = false;
    accept_thread_ = std::thread([this] { accept_loop(); });
}

void Server::close() {
    if (!listener_) return;
    stopping_ = true;
    listener_->stop();
    if (accept_thread_.joinable()) accept_thread_.join();
    while (true) {
        std::list<Worker> pending;
        {
            std::lock_guard lock(workers_mutex_);
            pending.swap(workers_);
        }
        if (pending.empty()) break;
        for (Worker& worker : pending) {
            if (worker.thread.joinable()) worker.thread.join();
        }
    }
    listener_->release();
    listener_.reset();
}

void Server::spawn(std::function<void()> work) {
    std::lock_guard lock(workers_mutex_);
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->done->load()) {
            it->thread.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    workers_.push_back({std::thread([work = std::move(work), done] {
                            work();
                            done->store(true);
                        }),
                        done});
}

void Server::accept_loop() {
    while (!stopping_) {
        std::shared_ptr<Stream> stream;
        try {
            stream = listener_->accept();
        } catch (const std::exception& error) {
            options_.on_error(error.what());
            continue;
        }
        if (!stream) return;
        spawn([this, stream] { serve(*stream); });
    }
}

void Server::serve(Stream& stream) {
    local_control::NewlineJsonFramer framer(options_.max_line_bytes);
    while (const std::optional<std::string> chunk = stream.read_some()) {
        std::vector<std::string> lines;
        try {
            lines = framer.push(*chunk);
        } catch (const local_control::LineTooLongError& error) {
            write(stream, {failed_response("invalid", "FRAME_TOO_LARGE", error.what()), {}});
            return;
        }
        for (const std::string& line : lines) {
            write(stream, handle_line(line, options_, stream.peer_pid(), [&](const Json& told) { return write_line(stream, told); }));
        }
    }
}

bool Server::write_line(Stream& stream, const Json& line) { return stream.write_all(lapilli::json::stringify(line) + '\n'); }

void Server::write(Stream& stream, const Dispatch& dispatch) {
    if (!write_line(stream, dispatch.response)) {
        options_.on_error("local-control response could not be written");
    }
    // Node runs afterReply from the write callback, which is called on failure too.
    if (!dispatch.after_reply) return;
    spawn([after_reply = dispatch.after_reply, delay = options_.after_reply_delay, on_error = options_.on_error] {
        std::this_thread::sleep_for(delay);
        try {
            after_reply();
        } catch (...) {
            on_error(message_of(std::current_exception()));
        }
    });
}

} // namespace excubitor::supervisor
