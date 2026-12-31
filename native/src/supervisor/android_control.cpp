// Domain: local-control
#include "supervisor/android_control.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <regex>
#include <stdexcept>
#include <system_error>

namespace excubitor::supervisor {
namespace {

using lapilli::Json;
namespace fs = std::filesystem;

constexpr std::chrono::milliseconds kAdbTimeout{60000};
constexpr std::size_t kAdbMaxBuffer = 64 * 1024;

std::string string_field(const Json& value, const char* key) {
    const auto found = value.find(key);
    return found != value.end() && found->is_string() ? found->get<std::string>() : std::string();
}

std::string trim(const std::string& text) { return lapilli::text::js_trim(text); }

std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find('\n', start);
        out.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) return out;
        start = end + 1;
    }
}

/** /^<prefix>\s*<rest>\s*$/m: some line is the prefix, then (after spaces) exactly `rest`. */
bool has_line(const std::string& text, const std::string& prefix, const std::string& rest) {
    for (const std::string& line : lines(text)) {
        if (line.compare(0, prefix.size(), prefix) != 0) continue;
        if (trim(line.substr(prefix.size())) == rest) return true;
    }
    return false;
}

bool has_line_starting(const std::string& text, const std::string& prefix) {
    for (const std::string& line : lines(text)) {
        if (line.compare(0, prefix.size(), prefix) == 0) return true;
    }
    return false;
}

void require_success(const AdbResult& result) {
    if (result.code == 0) return;
    std::string message = trim(result.stderr_text);
    if (message.empty()) message = trim(result.stdout_text);
    if (message.empty()) message = "ADB exited " + std::to_string(result.code);
    throw std::runtime_error(message);
}

bool is_absolute(const std::string& value) { return !value.empty() && lapilli::fs::from_utf8(value).is_absolute(); }

/** realpath(): throws with the path's own message when it does not exist. */
fs::path real_path(const fs::path& path) {
    std::error_code error;
    fs::path out = fs::canonical(path, error);
    if (error) throw std::runtime_error(error.message() + ", realpath '" + lapilli::fs::to_utf8(path) + "'");
    return out;
}

} // namespace

AndroidApp parse_android_app(const Json& value) {
    static const std::regex serial(R"(^[A-Za-z0-9._:-]+$)");
    static const std::regex package(R"(^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$)");
    static const std::regex activity(R"(^\.?[A-Za-z][A-Za-z0-9_.$]*$)");
    if (!value.is_object()) throw std::runtime_error("Invalid android config: expected object");
    for (auto it = value.begin(); it != value.end(); ++it) {
        const std::string& key = it.key();
        if (key != "adb" && key != "serial" && key != "apk" && key != "package" && key != "activity") {
            throw std::runtime_error("Invalid android config: unrecognized key " + key);
        }
    }
    const auto text = [&](const char* key) {
        const auto found = value.find(key);
        if (found == value.end() || !found->is_string()) throw std::runtime_error(std::string("Invalid android config: ") + key);
        return found->get<std::string>();
    };
    AndroidApp app{text("adb"), text("serial"), text("apk"), text("package"), text("activity")};
    const auto check = [](bool ok, const char* key) {
        if (!ok) throw std::runtime_error(std::string("Invalid android config: ") + key);
    };
    check(!app.adb.empty(), "adb");
    check(!app.serial.empty() && lapilli::text::js_length(app.serial) <= 128 && std::regex_match(app.serial, serial), "serial");
    check(!app.apk.empty(), "apk");
    check(std::regex_match(app.package, package), "package");
    check(std::regex_match(app.activity, activity), "activity");
    return app;
}

AndroidTarget::AndroidTarget(const Json& service, const AndroidDeps& deps) : deps_(deps) {
    const auto android = service.find("android");
    config_ = parse_android_app(android == service.end() ? Json() : *android);
    const std::string cwd = string_field(service, "cwd");
    if (!is_absolute(cwd) || !is_absolute(config_.adb)) throw std::runtime_error("Android service requires absolute cwd and adb paths");
    cwd_ = real_path(lapilli::fs::from_utf8(cwd));
    // A linked worktree has a .git file: only the owning repository may launch.
    std::error_code error;
    if (!fs::is_directory(cwd_ / ".git", error)) throw std::runtime_error("Android launch requires repository body, not a worktree");
    adb_ = real_path(lapilli::fs::from_utf8(config_.adb));
    const std::string name = lapilli::text::ascii_lower(lapilli::fs::to_utf8(adb_.filename()));
    if ((name != "adb" && name != "adb.exe") || !fs::is_regular_file(adb_, error)) {
        throw std::runtime_error("Configured adb is not an ADB executable");
    }
    const AdbResult state = run({"get-state"});
    if (state.code != 0 || trim(state.stdout_text) != "device") {
        throw std::runtime_error("Selected Android device is unavailable or unauthorized");
    }
}

AdbResult AndroidTarget::run(const std::vector<std::string>& args) const {
    lapilli::process::Spec spec;
    spec.argv = {lapilli::fs::to_utf8(adb_), "-s", config_.serial};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.cwd = cwd_;
    spec.timeout = kAdbTimeout;
    spec.max_stdout = kAdbMaxBuffer;
    spec.max_stderr = kAdbMaxBuffer;
    const lapilli::process::Result result = deps_.run ? deps_.run(spec) : lapilli::process::run(spec);
    if (result.spawn_error) throw std::runtime_error("spawn " + spec.argv[0] + " " + result.spawn_error->errno_name);
    if (result.timed_out) throw std::runtime_error("adb timed out after " + std::to_string(kAdbTimeout.count()) + "ms");
    if (result.output_overflow) throw std::runtime_error("adb output exceeded " + std::to_string(kAdbMaxBuffer) + " bytes");
    if (result.exit_code < 0) throw std::runtime_error("adb was terminated");
    return {result.exit_code, lapilli::text::sanitize_utf8(result.out), lapilli::text::sanitize_utf8(result.err)};
}

fs::path repository_apk(const fs::path& cwd, const std::string& configured) {
    const fs::path given = lapilli::fs::from_utf8(configured);
    const fs::path apk = real_path(given.is_absolute() ? given : cwd / given);
    const fs::path local = apk.lexically_relative(cwd);
    const std::string text = lapilli::fs::to_utf8(local);
    std::error_code error;
    const bool outside = text.empty() || text == "." || text == ".." || text.rfind("../", 0) == 0 || text.rfind("..\\", 0) == 0 ||
                         local.is_absolute();
    if (outside || !lapilli::text::ends_with(lapilli::text::ascii_lower(lapilli::fs::to_utf8(apk)), ".apk") ||
        !fs::is_regular_file(apk, error)) {
        throw std::runtime_error("APK must be a file inside the owning repository");
    }
    return apk;
}

Json android_status(const Json& service, const AndroidDeps& deps) {
    static const std::regex pid_list(R"(^\d+(\s+\d+)*$)");
    const AndroidTarget target(service, deps);
    const AdbResult result = target.run({"shell", "pidof", target.config().package});
    // pidof exits 1 when no process matches; any other failure is unknown.
    if (result.code != 0 && !(result.code == 1 && trim(result.stderr_text).empty() && trim(result.stdout_text).empty())) {
        require_success(result);
    }
    const std::string pids = trim(result.stdout_text);
    if (!pids.empty() && !std::regex_match(pids, pid_list)) throw std::runtime_error("Unexpected Android process status");
    Json payload = Json::object();
    payload["kind"] = "service-status";
    payload["code"] = string_field(service, "code");
    payload["runtime"] = string_field(service, "runtime");
    payload["state"] = pids.empty() ? "stopped" : "running";
    payload["running"] = !pids.empty();
    payload["pid"] = nullptr;
    return payload;
}

ControlResult control_android(const Json& service, const std::string& action, const AndroidDeps& deps) {
    ControlResult out;
    out.command = "android " + action + " " + string_field(service, "code");
    try {
        const AndroidTarget target(service, deps);
        // Check the input before stopping a running app on restart.
        std::optional<fs::path> apk;
        if (action != "stop") apk = repository_apk(target.cwd(), target.config().apk);
        if (action == "stop" || action == "restart") require_success(target.run({"shell", "am", "force-stop", target.config().package}));
        if (apk) {
            const AdbResult installed = target.run({"install", "-r", lapilli::fs::to_utf8(*apk)});
            require_success(installed);
            if (!has_line(installed.stdout_text, "Success", "")) throw std::runtime_error("ADB did not confirm APK installation");
            const AdbResult launched =
                target.run({"shell", "am", "start", "-W", "-n", target.config().package + "/" + target.config().activity});
            require_success(launched);
            if (!has_line(launched.stdout_text, "Status:", "ok") || has_line_starting(launched.stdout_text + launched.stderr_text, "Error:")) {
                throw std::runtime_error("Android activity launch was not confirmed");
            }
        }
        const Json status = android_status(service, deps);
        if (status.at("running").get<bool>() != (action != "stop")) {
            throw std::runtime_error("Android process state did not match the requested action");
        }
        out.ok = true;
        out.stdout_text = status.at("state").get<std::string>();
        out.exit_code = 0;
    } catch (const std::exception& error) {
        out.ok = false;
        out.stdout_text.clear();
        out.stderr_text = error.what();
        out.exit_code = -1;
    }
    return out;
}

} // namespace excubitor::supervisor
