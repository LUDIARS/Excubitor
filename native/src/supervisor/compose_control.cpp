// Domain: local-control
#include "supervisor/compose_control.hpp"

#include "catalog/yaml_js.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace excubitor::supervisor {
namespace {

using lapilli::Json;
namespace fs = std::filesystem;

constexpr const char* kVersionEnv = "EXCUBITOR_SERVICE_VERSION";
constexpr const char* kViteVersionEnv = "VITE_EXCUBITOR_SERVICE_VERSION";
constexpr const char* kOverrideLabel = "<runtime-version-override>";

std::string string_field(const Json& service, const char* key) {
    const auto found = service.find(key);
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

std::vector<std::string> string_list(const Json& service, const char* key) {
    std::vector<std::string> out;
    const auto found = service.find(key);
    if (found == service.end() || !found->is_array()) return out;
    for (const Json& item : *found) {
        if (item.is_string()) out.push_back(item.get<std::string>());
    }
    return out;
}

std::string replace_all(std::string text, const std::string& from, const std::string& to) {
    if (from.empty()) return text;
    std::size_t at = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
        text.replace(at, from.size(), to);
        at += to.size();
    }
    return text;
}

std::string join_command(const std::vector<std::string>& args) {
    std::string out = "docker";
    for (const std::string& arg : args) out += " " + arg;
    return out;
}

std::string append_diagnostic(const std::string& output, const std::string& diagnostic) {
    return output.empty() ? diagnostic : output + "\n" + diagnostic;
}

/** execDocker: the docker CLI with the bounded outputs. */
ControlResult exec_docker(const std::vector<std::string>& args, const process::EnvList& env, const std::vector<std::string>& display_args,
                          const ComposeDeps& deps) {
    lapilli::process::Spec spec;
    spec.argv = {"docker"};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.env = env;
    spec.timeout = kDockerControlTimeout;
    // Node keeps the last 64 KiB of each stream however long it is; both keep only the tail here.
    spec.max_stdout = 32u << 20;
    spec.max_stderr = kDockerOutputLimitBytes;
    spec.stderr_tail_only = true;
    const lapilli::process::Result result = deps.run ? deps.run(spec) : lapilli::process::run(spec);

    ControlResult out;
    out.command = join_command(display_args);
    const bool out_cut = result.out.size() > kDockerOutputLimitBytes;
    const std::string out_tail = out_cut ? result.out.substr(result.out.size() - kDockerOutputLimitBytes) : result.out;
    out.stdout_text = captured_docker_text(out_tail, out_cut || result.output_overflow);
    const std::string err_text = captured_docker_text(result.err, result.err_dropped > 0);
    if (result.spawn_error) {
        out.stderr_text = append_diagnostic(err_text, "spawn docker " + result.spawn_error->errno_name);
        return out;
    }
    if (result.timed_out) {
        out.stderr_text = append_diagnostic(err_text, "[timeout after " + std::to_string(kDockerControlTimeout.count()) + "ms]");
        return out;
    }
    out.stderr_text = err_text;
    out.ok = result.exit_code == 0 && !result.output_overflow;
    out.exit_code = result.exit_code;
    return out;
}

/** createComposeVersionOverride: a temporary directory holding compose.version.override.yaml. */
class VersionOverride {
public:
    VersionOverride(const Json& service, const std::string& version, const ComposeDeps& deps) : code_(string_field(service, "code")) {
        const std::string compose_file = string_field(service, "compose_file");
        if (compose_file.empty()) throw std::runtime_error("service " + code_ + " has no compose_file");
        if (lapilli::text::js_trim(version).empty()) {
            throw std::runtime_error("service " + code_ + " has an empty " + kVersionEnv);
        }
        const std::vector<std::string> names = compose_service_names(service, compose_file);
        if (names.empty()) {
            throw std::runtime_error("service " + code_ + " compose file declares no services for " + kVersionEnv + " injection");
        }
        std::error_code error;
        const fs::path root = deps.temp_root ? deps.temp_root() : fs::temp_directory_path(error);
        bool made = false;
        if (!error) {
            for (int attempt = 0; attempt < 8 && !made; ++attempt) {
                directory_ = root / ("excubitor-compose-version-" + lapilli::crypto::random_hex(3));
                made = fs::create_directory(directory_, error) && !error;
            }
        }
        if (!made) throw std::runtime_error("failed to create compose version override for service " + code_);
        path_ = directory_ / "compose.version.override.yaml";
        std::ofstream file(path_, std::ios::binary);
        file << render_compose_override(names, version);
        file.close();
        if (!file) {
            if (!remove()) throw std::runtime_error("failed to create and clean up compose version override for service " + code_);
            throw std::runtime_error("failed to create compose version override for service " + code_);
        }
    }
    VersionOverride(const VersionOverride&) = delete;
    VersionOverride& operator=(const VersionOverride&) = delete;
    ~VersionOverride() {
        if (!disposed_) remove();
    }

    const fs::path& path() const { return path_; }

    /** dispose(): throws when the directory cannot be removed (its path stays out of the message). */
    void dispose() {
        disposed_ = true;
        if (!remove()) throw std::runtime_error("failed to remove compose version override for service " + code_);
    }

private:
    bool remove() {
        std::error_code error;
        fs::remove_all(directory_, error);
        return !error;
    }

    std::string code_;
    fs::path directory_;
    fs::path path_;
    bool disposed_ = false;
};

/** redactOverridePath. */
ControlResult redact_override_path(ControlResult result, const fs::path& path) {
    const std::string native = lapilli::fs::to_utf8(path);
    std::string forward = native;
    for (char& c : forward) {
        if (c == '\\') c = '/';
    }
    for (const std::string& variant : {native, forward}) {
        result.stdout_text = replace_all(result.stdout_text, variant, kOverrideLabel);
        result.stderr_text = replace_all(result.stderr_text, variant, kOverrideLabel);
        result.command = replace_all(result.command, variant, kOverrideLabel);
    }
    return result;
}

} // namespace

std::string captured_docker_text(const std::string& output, bool truncated) {
    const std::string text = lapilli::text::js_trim(lapilli::text::sanitize_utf8(output));
    return truncated ? "[output truncated]\n" + text : text;
}

std::vector<std::string> compose_service_names(const Json& service, const std::string& compose_file) {
    const std::string code = string_field(service, "code");
    std::ifstream file(lapilli::fs::from_utf8(compose_file), std::ios::binary);
    if (!file) throw std::runtime_error("service " + code + " compose file could not be read for runtime version injection");
    std::ostringstream raw;
    raw << file.rdbuf();
    std::optional<Json> parsed;
    try {
        parsed = catalog::load_yaml(raw.str());
    } catch (const std::exception&) {
        // A YAML error can quote the source line, which may hold secrets.
        throw std::runtime_error("service " + code + " compose file is invalid YAML for runtime version injection");
    }
    const Json* services = nullptr;
    if (parsed && parsed->is_object()) {
        const auto found = parsed->find("services");
        if (found != parsed->end()) services = &*found;
    }
    if (services == nullptr || !services->is_object()) throw std::runtime_error("service " + code + " compose file has no services mapping");
    std::vector<std::string> names;
    for (auto it = services->begin(); it != services->end(); ++it) names.push_back(it.key());
    return names;
}

std::string render_compose_override(const std::vector<std::string>& service_names, const std::string& version) {
    const std::string quoted = lapilli::json::stringify(Json(version));
    std::string out = "services:";
    for (const std::string& name : service_names) {
        out += "\n  " + lapilli::json::stringify(Json(name)) + ":";
        out += "\n    environment:";
        out += std::string("\n      ") + kVersionEnv + ": " + quoted;
        out += std::string("\n      ") + kViteVersionEnv + ": " + quoted;
    }
    return out + "\n";
}

ControlResult control_docker_compose(const Json& service, const std::string& action, const process::EnvList& env, const ComposeDeps& deps) {
    const std::string runtime = string_field(service, "runtime");
    const std::string code = string_field(service, "code");
    if (runtime != "docker-compose") throw std::runtime_error("controlDockerCompose called for runtime=" + runtime);
    const std::string compose_file = string_field(service, "compose_file");
    if (compose_file.empty()) throw std::runtime_error("service " + code + " has no compose_file");

    const std::vector<std::string> compose_args{"compose", "-f", compose_file};
    std::vector<std::string> op_args;
    if (action == "start") {
        op_args = {"up", "-d"};
    } else if (action == "stop") {
        op_args = {"stop"};
    } else if (action == "restart") {
        // A compose restart keeps the old container environment: recreate so the version applies,
        // without starting dependencies as a side effect.
        op_args = {"up", "-d", "--force-recreate", "--no-deps"};
    } else {
        throw std::runtime_error("action " + action + " is invalid for docker compose");
    }
    for (const std::string& target : string_list(service, "services")) op_args.push_back(target);

    const auto concat = [](std::vector<std::string> head, const std::vector<std::string>& tail) {
        head.insert(head.end(), tail.begin(), tail.end());
        return head;
    };
    if (action == "stop") {
        const auto args = concat(compose_args, op_args);
        return exec_docker(args, env, args, deps);
    }

    const auto version = process::lookup_env(env, kVersionEnv);
    if (!version || version->empty()) throw std::runtime_error("service " + code + " is missing " + kVersionEnv);
    VersionOverride override_file(service, *version, deps);
    const std::string override_path = lapilli::fs::to_utf8(override_file.path());
    const auto args = concat(concat(compose_args, {"-f", override_path}), op_args);
    const auto display = concat(concat(compose_args, {"-f", kOverrideLabel}), op_args);
    ControlResult result = redact_override_path(exec_docker(args, env, display, deps), override_file.path());
    override_file.dispose();
    return result;
}

} // namespace excubitor::supervisor
