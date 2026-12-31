// Domain: startup-preflight
#include "preflight/service_checks.hpp"

#include "common/json_fields.hpp"
#include "common/local_redis.hpp"
#include "common/node_path.hpp"
#include "preflight/platform.hpp"
#include "process/launch_plan.hpp"
#include "process/native_exec.hpp"
#include "process/port_rules.hpp"
#include "supervisor/android_control.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <filesystem>
#include <system_error>
#include <vector>

namespace excubitor::preflight {
namespace {

namespace stdfs = std::filesystem;

constexpr std::size_t kMaxPackageJson = 4u << 20;

std::string text(const Json& service, const char* key) { return fields::text_or_empty(service, key); }

bool is_file(const std::string& path) {
    std::error_code ec;
    return stdfs::is_regular_file(lapilli::fs::from_utf8(path), ec);
}

bool is_directory(const std::string& path) {
    std::error_code ec;
    return stdfs::is_directory(lapilli::fs::from_utf8(path), ec);
}

/** What `node <path>` accepts: the file, the name without its ending, or a folder. */
bool is_module(const std::string& path) {
    return is_file(path) || is_directory(path) || is_file(path + ".js") || is_file(path + ".cjs") || is_file(path + ".mjs");
}

std::vector<std::string> split(std::string_view value, char separator) {
    std::vector<std::string> parts;
    while (true) {
        const auto end = value.find(separator);
        if (const auto part = value.substr(0, end); !part.empty()) parts.emplace_back(part);
        if (end == std::string_view::npos) return parts;
        value.remove_prefix(end + 1);
    }
}

/** The name without its folder and, for a Windows program, its ending; lower case. */
std::string program_name(const std::string& program) {
    std::string name = lapilli::text::ascii_lower(program.substr(program.find_last_of("/\\") + 1));
    for (const std::string_view ending : {".exe", ".cmd", ".bat"}) {
        if (name.ends_with(ending)) name.resize(name.size() - ending.size());
    }
    return name;
}

/** A place the declaration must name and that must exist. */
template <typename Exists>
    requires std::predicate<Exists, const std::string&>
bool check_place(Checks& out, const char* id, const std::string& path, const char* what, Exists exists) {
    if (path.empty()) {
        out.push_back({id, Status::fail, "", std::string(what) + " が宣言されていない"});
        return false;
    }
    const bool found = exists(path);
    out.push_back({id, found ? Status::ok : Status::fail, path, found ? "ある" : std::string(what) + " が無い"});
    return found;
}

/** A file the service runs: what a build makes is expected later when the start builds it. */
void missing_artifact(Checks& out, const Json& service, const std::string& path, const std::string& reason) {
    const bool built = !text(service, "build_command").empty();
    out.push_back({"build.artifact", built ? Status::warn : Status::fail, path,
                   built ? reason + "。起動時の build_command が作る前提 (起動セットの自動起動では飛ばされる)" : reason});
}

/** The script node / python would run: the first argument that is not an option. nullopt when it runs inline code. */
std::optional<std::string> script_argument(const std::string& program, const std::vector<std::string>& args) {
    const std::string name = program_name(program);
    const bool python = name.starts_with("python") || name == "py";
    if (name != "node" && !python) return std::nullopt;
    constexpr std::array inline_code = std::to_array<std::string_view>({"-e", "--eval", "-p", "--print", "-c", "-m", "--test"});
    constexpr std::array with_value = std::to_array<std::string_view>(
        {"-r", "--require", "--import", "--loader", "--experimental-loader", "-C", "--conditions", "-W", "-X"});
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (std::ranges::find(inline_code, args[i]) != inline_code.end()) return std::nullopt;
        if (std::ranges::find(with_value, args[i]) != with_value.end()) {
            ++i;
            continue;
        }
        if (!args[i].starts_with('-')) return args[i];
    }
    return std::nullopt;
}

std::optional<Json> read_package(const std::string& cwd) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::join(cwd, "package.json")), kMaxPackageJson);
    if (read.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(read.bytes));
    if (!parsed || !parsed->is_object()) return std::nullopt;
    return parsed;
}

/** `npm run <name>` and its short forms: the script must be in package.json. */
void check_npm_script(Checks& out, const std::string& cwd, const std::string& program, const std::vector<std::string>& args) {
    const std::string manager = program_name(program);
    if ((manager != "npm" && manager != "pnpm") || args.empty()) return;
    std::string script;
    if (args[0] == "run" || args[0] == "run-script") script = args.size() > 1 ? args[1] : "";
    else if (args[0] == "start") script = "start";
    else return;
    if (script.starts_with('-')) return;  // An option in between (`npm run --silent x`) is not read further.
    const auto package = read_package(cwd);
    const Json* scripts = package ? fields::member(*package, "scripts") : nullptr;
    const bool found = scripts != nullptr && !fields::text_or_empty(*scripts, script.c_str()).empty();
    out.push_back({"launch.script", found ? Status::ok : Status::fail, script,
                   found       ? "package.json にある"
                   : !package  ? "package.json を読めない"
                               : "package.json の scripts に無い"});
}

void check_node_modules(Checks& out, const std::string& cwd) {
    const auto package = read_package(cwd);
    const Json* dependencies = package ? fields::member(*package, "dependencies") : nullptr;
    if (dependencies == nullptr || !dependencies->is_object() || dependencies->empty()) return;
    // Node looks in every parent (a workspace installs at its root).
    for (stdfs::path folder = lapilli::fs::from_utf8(cwd); !folder.empty(); folder = folder.parent_path()) {
        const std::string candidate = lapilli::fs::to_utf8(folder / "node_modules");
        if (is_directory(candidate)) {
            out.push_back({"build.dependencies", Status::ok, candidate, "ある"});
            return;
        }
        if (folder == folder.parent_path()) break;
    }
    out.push_back({"build.dependencies", Status::warn, cwd, "node_modules が無い。依存の導入が要る見込み"});
}

std::string path_of(const Json& service, const env::Reader& env) {
    if (const Json* own = fields::member(service, "env")) {
        if (auto value = fields::text_or_empty(*own, "PATH"); !value.empty()) return value;
    }
    return env.get("PATH").value_or("");
}

void check_program(Checks& out, const Json& service, const env::Reader& env, const std::string& program,
                   const std::string& cwd) {
    const auto found = find_program(program, cwd, path_of(service, env));
    out.push_back({"launch.command", found ? Status::ok : Status::fail, program,
                   found ? "ある" : "実行ファイルが見つからない (調べたときの PATH で)"});
}

/** The declared executable of runtime native / app. */
void check_executable(Checks& out, const Json& service, const env::Reader& env, const std::string& runtime) {
    if (text(service, "exec").empty()) return;  // launch.plan names it.
    if (runtime == "native") {
        const std::string path = process::native_exec_of(service).value_or(text(service, "exec"));
        const auto problem = process::native_exec_problem(path);
        std::error_code ec;
        if (!problem) out.push_back({"build.artifact", Status::ok, path, "ある"});
        else if (stdfs::exists(lapilli::fs::from_utf8(path), ec)) out.push_back({"build.artifact", Status::fail, path, *problem});
        else missing_artifact(out, service, path, "実行ファイルが無い");
        return;
    }
    const std::string exec = text(service, "exec");
    if (const auto found = find_program(exec, text(service, "cwd"), path_of(service, env))) {
        out.push_back({"build.artifact", Status::ok, *found, "ある"});
    } else {
        missing_artifact(out, service, exec, "実行ファイルが無い");
    }
}

void check_process(Checks& out, const Json& service, const env::Reader& env, const std::string& runtime) {
    const std::string cwd = text(service, "cwd");
    const std::string script = text(service, "start_script");
    const bool scripted = runtime != "app" && runtime != "native" && !script.empty();
    const bool script_ready = !scripted || check_place(out, "path.start_script", script, "start_script", is_file);
    // app takes its executable's folder, and a start_script its own, when no cwd is declared.
    const bool needs_cwd = runtime != "app" && !scripted;
    const bool cwd_ready = !needs_cwd && cwd.empty() ? true : check_place(out, "path.cwd", cwd, "cwd", is_directory);

    if (runtime == "app" || runtime == "native") check_executable(out, service, env, runtime);
    if (runtime == "dev-process-md" && !scripted && !cwd_ready) return;  // dev-process.md is inside it.
    if (!script_ready) return;
    // A missing cwd was named above; plan on so that it does not hide the next gap.
    Json planned = service;
    if (cwd.empty() && needs_cwd) planned["cwd"] = ".";
    process::LaunchPlan plan;
    try {
        plan = process::plan_launch(planned);
        out.push_back({"launch.plan", Status::ok, "", "起動コマンドを組み立てられる"});
    } catch (const process::LaunchError& error) {
        out.push_back({"launch.plan", Status::fail, "", error.what()});
        return;
    }
    try {
        process::assert_hot_reload_allowed(service, plan.hot_reload);
        out.push_back({"launch.hot_reload", Status::ok, "", "watch・dev server ではない"});
    } catch (const process::LaunchError& error) {
        out.push_back({"launch.hot_reload", Status::fail, "", error.what()});
    }
    if (scripted || runtime == "app" || runtime == "native") return;
    check_program(out, service, env, plan.command, cwd);
    if (!cwd_ready) return;
    if (const auto file = script_argument(plan.command, plan.args)) {
        const std::string path = node_path::resolve(cwd, *file);
        if (is_module(path)) out.push_back({"build.artifact", Status::ok, path, "ある"});
        else missing_artifact(out, service, path, "起動するファイルが無い");
    }
    check_npm_script(out, cwd, plan.command, plan.args);
    if (runtime != "python") check_node_modules(out, cwd);
}

void check_android(Checks& out, const Json& service) {
    const Json* declared = fields::member(service, "android");
    try {
        const auto app = supervisor::parse_android_app(declared == nullptr ? Json(nullptr) : *declared);
        out.push_back({"launch.plan", Status::ok, "", "android の設定が正しい"});
    } catch (const std::exception& error) {
        out.push_back({"launch.plan", Status::fail, "", error.what()});
    }
    if (declared == nullptr) return;
    const std::string cwd = text(service, "cwd");
    const std::string adb = fields::text_or_empty(*declared, "adb");
    const std::string apk = fields::text_or_empty(*declared, "apk");
    if (!adb.empty()) {
        const bool found = platform::is_program(node_path::resolve(cwd, adb));
        out.push_back({"launch.command", found ? Status::ok : Status::fail, adb, found ? "ある" : "adb が無い"});
    }
    if (!apk.empty()) {
        if (is_file(node_path::resolve(cwd, apk))) out.push_back({"build.artifact", Status::ok, apk, "ある"});
        else missing_artifact(out, service, apk, "apk が無い");
    }
}

} // namespace

std::optional<std::string> find_program(std::string_view program, std::string_view cwd, std::string_view path) {
    if (program.empty()) return std::nullopt;
    const auto complete = [](const std::string& base) -> std::optional<std::string> {
        for (const std::string_view ending : platform::program_endings()) {
            std::string candidate = base + std::string(ending);
            if (platform::is_program(candidate)) return candidate;
        }
        return std::nullopt;
    };
    const std::string name(program);
    if (lapilli::fs::from_utf8(name).is_absolute()) return complete(name);
    if (name.find_first_of("/\\") != std::string::npos) return complete(node_path::resolve(std::string(cwd), name));
    for (const std::string& folder : split(path, platform::path_separator())) {
        if (auto found = complete(node_path::join(folder, name))) return found;
    }
    return std::nullopt;
}

void check_launch(const Json& service, const env::Reader& env, Checks& out) {
    const bool disabled = fields::is_true(service, "disabled");
    out.push_back({"service.disabled", disabled ? Status::fail : Status::ok, "",
                   disabled ? "catalog で無効になっている" : "有効"});
    const std::string runtime = text(service, "runtime");
    const bool local = process::is_local_process_runtime(runtime);
    if (!local && runtime != "docker-compose" && runtime != "android") {
        out.push_back({"service.runtime", Status::fail, runtime, "この runtime は Excubitor から起動できない"});
        return;
    }
    out.push_back({"service.runtime", Status::ok, runtime, "起動できる runtime"});
    if (local) check_process(out, service, env, runtime);
    if (runtime == "android") check_android(out, service);
    if (runtime == "docker-compose") {
        check_place(out, "path.compose_file", text(service, "compose_file"), "compose_file", is_file);
        check_program(out, service, env, "docker", text(service, "cwd"));
    }
    if (text(service, "code") == local_redis::code) {
        try {
            local_redis::check_start(service, false);
        } catch (const std::exception& error) {
            out.push_back({"launch.plan", Status::fail, local_redis::code, error.what()});
        }
    }
}

} // namespace excubitor::preflight
