// Domain: secret-launcher
#include "secret_launcher/launch.hpp"

#include "secret_launcher/private_dir.hpp"
#include "secret_launcher/redactor.hpp"
#include "secret_launcher/secret_file.hpp"

#include <lapilli/text.hpp>

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <regex>
#include <set>
#include <stdexcept>
#include <thread>

namespace excubitor::secret_launcher {
namespace {

void check_shape(const LaunchOptions& options) {
    static const std::regex kKey("[a-z][a-z0-9-]{0,31}");
    static const std::regex kSecret("[A-Z][A-Z0-9_]*");
    assert_launch_name(options.name);
    std::set<std::string> keys;
    for (const auto& file : options.files) {
        if (!std::regex_match(file.key, kKey) || !keys.insert(file.key).second) throw std::runtime_error("files need unique lowercase keys");
    }
    if (options.files.empty()) throw std::runtime_error("files need unique lowercase keys");
    if (options.secrets.empty()) throw std::runtime_error("secretEnv must list at least one variable");
    std::string missing;
    for (const auto& [name, value] : options.secrets) {
        if (!std::regex_match(name, kSecret)) throw std::runtime_error("invalid secret env name: " + name);
        if (lapilli::text::js_trim(value).empty()) missing += (missing.empty() ? "" : ", ") + name;
    }
    if (!missing.empty()) throw std::runtime_error("required secret env is not set: " + missing);
}

/** The files of one launch; what is still there goes when this does. */
class Files {
public:
    Files() = default;
    ~Files() { (void)remove(); }
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;

    void write(const std::string& dir, const LaunchOptions& options) {
        std::map<std::string, std::string> secrets(options.secrets.begin(), options.secrets.end());
        std::vector<std::string> contents;
        for (const auto& file : options.files) contents.push_back(file.render(secrets));
        for (std::size_t i = 0; i < contents.size(); ++i) {
            written_.push_back(write_secret_file(dir, contents[i], options.files[i].extension));
            paths_[options.files[i].key] = written_.back();
        }
    }
    [[nodiscard]] const SecretPaths& paths() const { return paths_; }
    /** False when one could not be deleted. */
    bool remove() {
        std::erase_if(written_, [](const std::string& path) { return remove_secret_file(path); });
        return written_.empty();
    }

private:
    std::vector<std::string> written_;
    SecretPaths paths_;
};

/** One launch from its folder to the running child. */
class Launch final : public Service {
public:
    Launch(const LaunchOptions& options, const OnceOptions& once) : name_(options.name), redactor_(values_of(options)), out_(redactor_), err_(redactor_), sink_out_(options.out), sink_err_(options.err) {
        const std::string dir = options.secret_dir.value_or("").empty() ? default_secret_dir(options.name, env::process_reader()) : *options.secret_dir;
        ensure_private_dir(dir);
        const Swept swept = sweep_leftovers(dir);
        if (swept.removed > 0) say("removed " + std::to_string(swept.removed) + " secret file(s) left by an earlier launch");
        if (swept.failed > 0) throw std::runtime_error(std::to_string(swept.failed) + " secret file(s) left by an earlier launch could not be removed");
        try {
            files_.write(dir, options);
            start(options, once);
        } catch (const std::exception& error) {
            fail(redactor_.redact(error.what()));
        }
    }
    ~Launch() override {
        if (child_) child_->kill();
    }

    /** The files go; `failure` (when not empty) or their staying is thrown. */
    void clean_up(const std::string& failure, const std::string& done) {
        if (!failure.empty() && child_) child_->kill();
        if (!files_.remove()) {
            if (child_) child_->kill();
            say("a secret file could not be deleted; it will be removed on the next launch");
            throw std::runtime_error(failure.empty() ? "secret file could not be deleted after launch" : failure);
        }
        if (!failure.empty()) throw std::runtime_error(failure);
        say(done);
    }
    [[noreturn]] void fail(const std::string& why) {
        clean_up(why, {});
        throw std::runtime_error(why);
    }
    void stop() override { child_->stop(); }
    std::optional<process::ChildExit> wait(std::chrono::milliseconds limit) override {
        std::unique_lock lock(mutex_);
        ended_.wait_for(lock, limit, [this] { return exit_.has_value(); });
        return exit_;
    }
    process::ChildExit wait() {
        std::unique_lock lock(mutex_);
        ended_.wait(lock, [this] { return exit_.has_value(); });
        return *exit_;
    }

private:
    static std::vector<std::string> values_of(const LaunchOptions& options) {
        std::vector<std::string> values;
        for (const auto& [unused, value] : options.secrets) values.push_back(value);
        return values;
    }
    void say(const std::string& message) { tell(sink_err_, "[" + name_ + "] " + redactor_.redact(message) + "\n"); }
    void tell(const std::function<void(std::string_view)>& sink, const std::string& text) {
        std::lock_guard lock(sink_mutex_);
        if (sink && !text.empty()) sink(text);
    }

    void start(const LaunchOptions& options, const OnceOptions& once) {
        process::PipedChildOptions child;
        child.program = options.command;
        child.args = options.args(files_.paths());
        child.cwd = options.cwd;
        child.env = EnvList{};
        for (const auto& entry : options.env) {
            const bool secret = std::any_of(options.secrets.begin(), options.secrets.end(), [&entry](const auto& item) { return lapilli::text::ascii_iequals(item.first, entry.first); });
            if (!secret) child.env->push_back(entry);
        }
        if (options.extra_env) {
            for (auto& entry : options.extra_env(files_.paths())) {
                std::erase_if(*child.env, [&entry](const auto& item) { return item.first == entry.first; });
                child.env->push_back(std::move(entry));
            }
        }
        child.input = once.input;
        if (once.raw_output) {
            child.on_output = [this, take = once.raw_output, broken = false](std::string_view bytes) mutable {
                if (broken) return;
                try {
                    take(bytes);
                } catch (const std::exception&) {
                    broken = true;
                    child_->kill();
                }
            };
        } else {
            child.on_output = [this](std::string_view bytes) { tell(sink_out_, out_.take(bytes)); };
        }
        child.on_error = [this](std::string_view bytes) { tell(sink_err_, err_.take(bytes)); };
        child.on_exit = [this](const process::ChildExit& exit) {
            tell(sink_out_, out_.end());
            tell(sink_err_, err_.end());
            std::lock_guard lock(mutex_);
            exit_ = exit;
            ended_.notify_all();
        };
        child_ = std::make_unique<process::PipedChild>(std::move(child));
        try {
            child_->start();
        } catch (const std::exception& error) {
            const std::string text = error.what();
            throw std::runtime_error("could not start: " + text.substr(text.rfind(' ') + 1));
        }
    }

    std::string name_;
    Redactor redactor_;
    Redactor::Stream out_;
    Redactor::Stream err_;
    std::function<void(std::string_view)> sink_out_;
    std::function<void(std::string_view)> sink_err_;
    std::mutex sink_mutex_;
    Files files_;
    std::mutex mutex_;
    std::condition_variable ended_;
    std::optional<process::ChildExit> exit_;
    std::unique_ptr<process::PipedChild> child_;
};

} // namespace

process::ChildExit run_once(const LaunchOptions& options, const OnceOptions& once) {
    check_shape(options);
    Launch launch(options, once);
    const auto exit = launch.wait();
    launch.clean_up({}, "finished; secret files deleted");
    return exit;
}

std::unique_ptr<Service> start_service(const LaunchOptions& options, const ServiceOptions& service) {
    check_shape(options);
    auto launch = std::make_unique<Launch>(options, OnceOptions{});
    const auto until = std::chrono::steady_clock::now() + service.ready_timeout;
    for (;;) {
        if (service.ready()) break;
        if (const auto exit = launch->wait(service.ask_every)) launch->fail("exited before it was ready (code " + (exit->code ? std::to_string(*exit->code) : "null") + ")");
        if (std::chrono::steady_clock::now() >= until) launch->fail("not ready within " + std::to_string(service.ready_timeout.count()) + " ms");
    }
    launch->clean_up({}, "ready; secret files deleted");
    return launch;
}

std::function<bool()> tcp_ready(int port) {
    if (port < 1 || port > 65535) throw std::runtime_error("tcpReady needs a port from the catalog");
    return [port] {
        namespace asio = boost::asio;
        asio::io_context io;
        asio::ip::tcp::socket socket(io);
        bool connected = false;
        socket.async_connect({asio::ip::address_v4::loopback(), static_cast<std::uint16_t>(port)}, [&connected](const boost::system::error_code& error) { connected = !error; });
        io.run_for(std::chrono::seconds(1));
        return connected;
    };
}

std::string describe_exit(const process::ChildExit& exit) {
    return "(code " + (exit.code ? std::to_string(*exit.code) : "none") + (exit.signal.empty() ? "" : ", signal " + exit.signal) + ")";
}

} // namespace excubitor::secret_launcher
