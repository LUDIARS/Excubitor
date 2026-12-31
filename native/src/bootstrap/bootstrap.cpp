// Domain: service-startup
#include "bootstrap/bootstrap.hpp"

#include "backend/catalog_state.hpp"
#include "common/file_digest.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/service_agent_token.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <stdexcept>

namespace excubitor::bootstrap {
namespace {

namespace stdfs = std::filesystem;
using operations::Job;
using operations::Outcome;
using std::runtime_error;

stdfs::path path_of(const std::string& text) { return lapilli::fs::from_utf8(text); }

/** lstat */
stdfs::file_type type_of(const std::string& path) {
    std::error_code ec;
    return stdfs::symlink_status(path_of(path), ec).type();
}

std::string real_path(const std::string& path) {
    std::error_code ec;
    const auto real = stdfs::canonical(path_of(path), ec);
    if (ec) throw runtime_error("Cannot resolve " + path);
    return node_path::resolve(lapilli::fs::to_utf8(real));
}

/** How a path is compared: Windows takes any case. */
std::string comparable(const std::string& path) {
#ifdef _WIN32
    return lapilli::text::ascii_lower(node_path::resolve(path));
#else
    return node_path::resolve(path);
#endif
}

/** directory(): a real folder with no link on the way to it. */
std::string real_directory(const std::string& path) {
    const auto type = type_of(path);
    if (type == stdfs::file_type::not_found) throw runtime_error("ENOENT: no such file or directory, lstat '" + path + "'");
    if (type != stdfs::file_type::directory) throw runtime_error("Expected a real directory: " + path);
    const std::string real = real_path(path);
    if (comparable(real) != comparable(path)) throw runtime_error("Symlink ancestor is not allowed: " + path);
    return real;
}

/** mkdir that takes a folder that is there already. */
void ensure_directory(const std::string& path, stdfs::perms permissions) {
    std::error_code ec;
    if (stdfs::create_directory(path_of(path), ec)) stdfs::permissions(path_of(path), permissions, ec);
    else if (ec) throw runtime_error("cannot make the folder " + path);
}

void clone_from_github(const std::string& repository, const std::string& target, const std::string& root, const process::ExecCapture& exec) {
    // One fixed address and branch, no shell, no submodules. What a broken clone left stays for someone to look at.
    const auto result = exec("git", {"-c", "credential.interactive=false", "clone", "--branch", "main", "--single-branch", "--",
                                     "https://github.com/" + repository + ".git", target},
                             root, std::chrono::minutes(5), false);
    if (!result.ok) throw runtime_error("clone failed; inspect checkout and Git credentials on the destination");
}

using Cloner = std::function<void(const std::string& repository, const std::string& target, const std::string& root)>;

/** serviceCheckout: the clean main checkout of the repository; `clone` unset, it must be there already. */
std::string service_checkout(const std::string& repository, const Cloner& clone, const Deps& deps) {
    if (!operations::is_bootstrap_repository(repository)) throw runtime_error("Repository is not approved for bootstrap: " + repository);
    const std::string name = operations::bootstrap_checkout_name(repository);
    const std::string root = real_directory(deps.ars_root);
    const std::string lower = lapilli::text::ascii_lower(name);
    if (lower == "excubitor" || lower == "castra") throw runtime_error("Bootstrap cannot clone Excubitor or the workspace root");
    const std::string target = node_path::join(root, name);
    if (type_of(target) == stdfs::file_type::not_found) {
        if (!clone) throw runtime_error("Checkout is missing");
        ensure_directory(target, stdfs::perms::owner_all | stdfs::perms::group_read | stdfs::perms::group_exec);
    }
    (void)real_directory(target);
    if (clone && stdfs::is_empty(path_of(target))) clone(repository, target, root);
    (void)real_directory(node_path::join(target, ".git"));
    const auto git = [&](const std::vector<std::string>& args) {
        const auto result = deps.exec("git", args, target, std::chrono::seconds(15), false);
        return result.ok ? std::optional(lapilli::text::js_trim(result.stdout_text)) : std::nullopt;
    };
    if (git({"remote", "get-url", "origin"}) != "https://github.com/" + repository + ".git") throw runtime_error("Checkout origin mismatch");
    if (git({"branch", "--show-current"}) != "main") throw runtime_error("Checkout must be on main");
    if (git({"status", "--porcelain"}) != "") throw runtime_error("Checkout is dirty; no automatic reset or pull");
    return target;
}

/** bootstrapService: what the catalog says now, after the clone. */
Json catalog_service(const std::string& code, const std::string& checkout, const std::string& repository, const Deps& deps) {
    const Json catalog = deps.load_catalog();
    const Json* service = backend::find_service(catalog, code);
    const std::string cwd = service == nullptr ? "" : fields::text_or_empty(*service, "cwd");
    if (cwd.empty() || fields::is_true(*service, "disabled") || fields::text(*service, "repo") != repository ||
        node_path::resolve(cwd) != node_path::resolve(checkout)) {
        throw runtime_error("Service catalog must declare matching code, repository and checkout cwd");
    }
    if (fields::is_true(*service, "autostart")) throw runtime_error("Bootstrap requires autostart=false until setup and import are complete");
    return *service;
}

void require_stopped(const std::string& code, const std::string& actor, const Deps& deps) {
    local_control::RequestInput input;
    input.target = local_control::Target::service(code);
    input.action = "status";
    input.actor = actor;
    const Json response = deps.control->request(input);
    const auto status = local_control::payload_of(response, "service-status");
    if (!fields::is_true(response, "ok") || !status || fields::boolean(*status, "running") != false || fields::text(*status, "state") != "stopped") {
        throw runtime_error("Service must be confirmed stopped before setup or data migration");
    }
}

void run_hook(const std::string& checkout, const std::string& script, const std::vector<std::string>& args, const std::string& code, const Deps& deps) {
    const std::string path = contained_file(checkout, script);
    std::optional<std::string> token;
    try {
        token = deps.service_token(code);
    } catch (const std::exception&) {
        // Without a key of its own the script falls back to the token file, as a service does.
    }
    const HookResult result = deps.run_script(path, args, checkout, hook_env(*deps.env, token));
    if (!result.started) throw runtime_error("Cannot start service-owned script: " + script);
    if (result.timed_out || result.exit_code != 0) {
        throw runtime_error("Service-owned script failed: " + script + (result.timed_out ? " (timeout)" : " (exit " + std::to_string(result.exit_code) + ")"));
    }
}

/** data/transfers/<code>, for this user only. */
std::string transfer_directory(const std::string& code, const std::string& root) {
    std::string path = real_directory(node_path::resolve(root));
    for (const std::string& part : {std::string("data"), std::string("transfers"), code}) {
        path = node_path::join(path, part);
        ensure_directory(path, stdfs::perms::owner_all);
        (void)real_directory(path);
    }
    return path;
}

std::string export_data(const std::string& checkout, const Manifest& manifest, const std::string& artifact, const Deps& deps) {
    const std::string folder = transfer_directory(manifest.service, deps.root);
    const std::string path = node_path::join(folder, artifact + ".bundle");
    if (type_of(path) != stdfs::file_type::not_found) throw runtime_error("Export artifact already exists; use a new artifact identifier");
    run_hook(checkout, manifest.export_script, {"--output", path}, manifest.service, deps);
    (void)contained_file(folder, artifact + ".bundle");
    std::error_code ignored;
    stdfs::permissions(path_of(path), stdfs::perms::owner_read | stdfs::perms::owner_write, ignored);
    return "artifact=" + artifact + " sha256=" + file_sha256(path);
}

std::string import_data(const std::string& checkout, const Manifest& manifest, const Json& options, const Deps& deps) {
    const std::string artifact = fields::text_or_empty(options, "artifact");
    std::string configured = deps.env->get("EXCUBITOR_TAILDROP_DIR").value_or("");
    if (configured.empty()) configured = node_path::join(secrets::home_dir(*deps.env), "taildrop");
    if (!node_path::is_absolute(configured)) throw runtime_error("EXCUBITOR_TAILDROP_DIR must be absolute");
    const std::string folder = real_directory(configured);
    const auto expected = fields::text(options, "sha256");
    if (!expected || expected->empty()) throw runtime_error("Import requires expected sha256 from the source export");
    (void)contained_file(folder, artifact + ".bundle");
    const std::string path = node_path::join(folder, artifact + ".bundle");
    if (file_sha256(path) != *expected) throw runtime_error("Transfer checksum mismatch");
    run_hook(checkout, manifest.import_script, {"--input", path, "--sha256", *expected}, manifest.service, deps);
    return "Imported artifact=" + artifact;
}

/** One request; `step` is where it is, for the record of a failure. */
Outcome run_steps(const Job& job, const Json* existing, const Deps& deps, std::string& step) {
    const auto& operation = job.operation;
    if (operation.target.self) throw runtime_error("Service target required");
    const std::string& code = operation.target.code;
    const bool bootstrap = operation.action == "bootstrap";
    const Json* options = fields::member(operation.meta, bootstrap ? "bootstrap" : "data");
    const auto repository = bootstrap ? (options == nullptr ? std::nullopt : fields::text(*options, "repository"))
                                      : (existing == nullptr ? std::nullopt : fields::text(*existing, "repo"));
    if (!repository || repository->empty()) throw runtime_error("Service repository is required");
    step = "clone";
    Cloner clone;
    if (bootstrap && operation.source == "mesh") {
        if (!job.requester) throw runtime_error("mesh source requires the requesting peer");
        clone = [&](const std::string& repo, const std::string& target, const std::string& root) {
            operations::clone_from_mesh(*job.requester, repo, target, root, deps.mesh);
        };
    } else if (bootstrap) {
        clone = [&](const std::string& repo, const std::string& target, const std::string& root) { clone_from_github(repo, target, root, deps.exec); };
    }
    if (bootstrap) job.progress->enter("clone");
    const std::string checkout = service_checkout(*repository, clone, deps);
    job.record({step, true, *repository + " main checkout verified"});
    step = "preflight";
    job.progress->enter("check");
    const Manifest manifest = read_manifest(checkout, code);
    (void)catalog_service(code, checkout, *repository, deps);
    require_stopped(code, job.actor, deps);
    job.record({step, true, "Contract and stopped state verified"});
    if (!bootstrap) {
        step = operation.action;
        job.progress->enter("transfer");
        const std::string artifact = options == nullptr ? "" : fields::text_or_empty(*options, "artifact");
        if (!operations::is_artifact_name(artifact)) throw runtime_error("Invalid artifact identifier");
        const std::string detail = operation.action == "data-export" ? export_data(checkout, manifest, artifact, deps) : import_data(checkout, manifest, *options, deps);
        job.progress->result("artifact", artifact);
        if (const auto at = detail.find("sha256="); at != std::string::npos) job.progress->result("sha256", detail.substr(at + 7));
        job.record({step, true, detail});
        return {};
    }
    step = "setup";
    job.progress->enter("setup");
    run_hook(checkout, manifest.setup, {}, manifest.service, deps);
    job.record({step, true, "Service-owned setup completed"});
    if (!fields::boolean(*options, "start").value_or(true)) return {};
    step = "start";
    job.progress->enter("start");
    // Read again: the setup must not have moved the service elsewhere.
    (void)catalog_service(code, checkout, *repository, deps);
    const auto started = job.progress->control({code, "start", job.actor, false});
    if (started ? !started->ok : !fields::is_true(deps.control->control(code, "start", job.actor), "ok")) throw runtime_error("Supervisor start failed; inspect service logs");
    job.record({step, true, "Supervisor start completed"});
    return {};
}

/** scripts/<name>.mjs, with no way out of the folder. */
std::string script_of(const Json& value, const char* key) {
    const std::string text = fields::text_or_empty(value, key);
    constexpr std::string_view kFolder = "scripts/";
    constexpr std::string_view kEnding = ".mjs";
    const bool framed = text.size() > kFolder.size() + kEnding.size() && text.starts_with(kFolder) && text.ends_with(kEnding);
    const std::string name = framed ? text.substr(kFolder.size(), text.size() - kFolder.size() - kEnding.size()) : "";
    const auto allowed = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '-'; };
    if (name.empty() || !std::all_of(name.begin(), name.end(), allowed)) throw runtime_error(std::string("Bootstrap manifest: ") + key + " must be scripts/<name>.mjs");
    return text;
}

void only_keys(const Json& value, const std::vector<std::string>& keys) {
    if (!value.is_object()) throw runtime_error("Bootstrap manifest: expected an object");
    for (const auto& item : value.items()) {
        if (std::find(keys.begin(), keys.end(), item.key()) == keys.end()) throw runtime_error("Bootstrap manifest: unknown key " + item.key());
    }
}

} // namespace

std::string contained_file(const std::string& root, const std::string& name) {
    const std::string path = node_path::join(root, name);
    const auto type = type_of(path);
    if (type == stdfs::file_type::not_found) throw runtime_error("ENOENT: no such file or directory, lstat '" + path + "'");
    if (type != stdfs::file_type::regular) throw runtime_error("Expected a regular file: " + name);
    // Both resolved: a temporary folder may be spelled with a short name or through a link.
    const std::string actual = real_path(path);
    const std::string base = real_path(root);
    const std::string inside = comparable(actual);
    const std::string outer = comparable(base);
    const bool contained = inside.size() > outer.size() && inside.starts_with(outer) &&
                           (outer.back() == '/' || outer.back() == '\\' || inside[outer.size()] == '/' || inside[outer.size()] == '\\');
    if (!contained) throw runtime_error("File escapes checkout");
    return actual;
}

Manifest read_manifest(const std::string& checkout, const std::string& code) {
    constexpr std::size_t kMaxBytes = 1u << 20;
    if (!secrets::is_service_code(code)) throw runtime_error("Invalid bootstrap service code");
    // A broken file for this service must never fall back to another setup.
    const std::string own = "excubitor.bootstrap." + code + ".json";
    const bool has_own = type_of(node_path::join(checkout, own)) != stdfs::file_type::not_found;
    const std::string path = contained_file(checkout, has_own ? own : "excubitor.bootstrap.json");
    const auto file = lapilli::fs::read_file(path_of(path), kMaxBytes);
    const auto document = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    if (!document) throw runtime_error("Bootstrap manifest is not JSON");
    only_keys(*document, {"version", "service", "setup", "data"});
    if (fields::number(*document, "version") != 1.0) throw runtime_error("Bootstrap manifest: version must be 1");
    const Json* data = fields::member(*document, "data");
    if (data == nullptr) throw runtime_error("Bootstrap manifest: data is required");
    only_keys(*data, {"export", "import"});
    Manifest manifest{fields::text_or_empty(*document, "service"), script_of(*document, "setup"), script_of(*data, "export"), script_of(*data, "import")};
    if (manifest.service.empty() || manifest.service != code) throw runtime_error("Bootstrap service identity mismatch");
    // Every script must be there before the first one changes anything.
    for (const auto& script : {manifest.setup, manifest.export_script, manifest.import_script}) (void)contained_file(checkout, script);
    return manifest;
}

std::vector<std::pair<std::string, std::string>> hook_env(const env::Reader& env, const std::optional<std::string>& service_token) {
    int port = 17332;
    if (const std::string text = env.get("EXCUBITOR_PORT").value_or(""); !text.empty()) {
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), port);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || port < 1 || port > 65535) {
            throw runtime_error("invalid EXCUBITOR_PORT for service-owned script");
        }
    }
    std::vector<std::pair<std::string, std::string>> out{{"EXCUBITOR_PORT", std::to_string(port)},
                                                         {"EXCUBITOR_URL", "http://127.0.0.1:" + std::to_string(port)},
                                                         {"EXCUBITOR_AGENT_TOKEN_PATH", secrets::agent_token_path(env)}};
    if (service_token) out.emplace_back("EXCUBITOR_AGENT_TOKEN", *service_token);
    return out;
}

HookResult run_node_script(const std::string& node, const std::string& script, const std::vector<std::string>& args, const std::string& cwd,
                           const std::vector<std::pair<std::string, std::string>>& env) {
    lapilli::process::Spec spec;
    spec.argv = {node, script};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.cwd = path_of(cwd);
    spec.env = env;
    spec.timeout = std::chrono::minutes(15);
    spec.capture_stdout = false;
    spec.stderr_tail_only = true;
    spec.max_stderr = 4096;
    const auto result = lapilli::process::run(spec);
    return {!result.spawn_error, result.timed_out, result.exit_code};
}

Outcome run(const Job& job, const Json* existing, const Deps& deps) {
    std::string step = "validate";
    try {
        return run_steps(job, existing, deps, step);
    } catch (const std::exception& error) {
        const operations::StepResult failed{step, false, error.what()};
        job.record(failed);
        return Outcome::failed_at(failed);
    }
}

} // namespace excubitor::bootstrap
