// Domain: session-run
#include "session_run/plan.hpp"

#include "common/node_path.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <set>
#include <utility>

namespace excubitor::session_run {

using lapilli::Json;

namespace {

constexpr std::size_t kMaxText = 1u << 20;
constexpr std::size_t kMaxProducts = 200;
constexpr std::string_view kOpen = "{input.";
constexpr std::string_view kOpenFile = "{inputFile.";
constexpr std::string_view kFilesDir = "{filesDir}";

[[noreturn]] void fail(const std::string& what) { throw PlanError(what); }

Json parse(std::string_view text, const char* name) {
    if (text.size() > kMaxText) fail(std::string(name) + " is too long");
    auto value = lapilli::json::try_parse(std::string(text));
    if (!value || !value->is_object()) fail(std::string(name) + " must be a JSON object");
    return std::move(*value);
}

void only(const Json& object, const std::string& at, std::initializer_list<std::string_view> known) {
    for (const auto& [name, unused] : object.items()) {
        if (std::find(known.begin(), known.end(), name) == known.end()) fail(at + ": unknown field " + name.substr(0, 64));
    }
}

bool has_control(const std::string& text) {
    return std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
}

std::string text_of(const Json& value, const std::string& at, std::size_t max = 4096) {
    if (!value.is_string()) fail(at + " must be a string");
    auto out = value.get<std::string>();
    if (out.empty() || out.size() > max || has_control(out)) fail(at + " must be 1 to " + std::to_string(max) + " characters without control characters");
    return out;
}
std::string text_at(const Json& object, const std::string& at, const char* name, std::size_t max = 4096) {
    const auto it = object.find(name);
    if (it == object.end()) fail(at + "." + name + " is required");
    return text_of(*it, at + "." + name, max);
}

/** The letters the ledger allows in its names. */
std::string token_at(const Json& object, const std::string& at, const char* name, std::size_t max = 200) {
    auto out = text_at(object, at, name, max);
    const bool plain = std::all_of(out.begin(), out.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ':' || c == '/' || c == '@';
    });
    if (!plain) fail(at + "." + name + " has a character that is not allowed");
    return out;
}

std::vector<std::string> texts_at(const Json& object, const std::string& at, const char* name) {
    std::vector<std::string> out;
    const auto it = object.find(name);
    if (it == object.end()) return out;
    if (!it->is_array() || it->size() > 200) fail(at + "." + name + " must be a list of at most 200 strings");
    for (std::size_t i = 0; i < it->size(); ++i) out.push_back(text_of((*it)[i], at + "." + name + "[" + std::to_string(i) + "]"));
    return out;
}

std::map<std::string, std::string> map_at(const Json& object, const std::string& at, const char* name) {
    std::map<std::string, std::string> out;
    const auto it = object.find(name);
    if (it == object.end()) return out;
    if (!it->is_object() || it->size() > 40) fail(at + "." + name + " must be an object of at most 40 strings");
    for (const auto& [key, value] : it->items()) out.emplace(key, text_of(value, at + "." + name + "." + key.substr(0, 64)));
    return out;
}

bool is_loopback(const std::string& host) { return host == "127.0.0.1" || host == "localhost" || host == "[::1]" || host == "::1"; }

std::string worker_endpoint_of(const Json& root) {
    auto text = text_at(root, "config", "workerEndpoint", 200);
#ifdef _WIN32
    constexpr std::string_view kPipe = R"(\\.\pipe\)";
    const bool local = text.starts_with(kPipe) && text.size() > kPipe.size() && text.find('\\', kPipe.size()) == std::string::npos;
#else
    const bool local = text.starts_with('/');
#endif
    if (!local) fail("config.workerEndpoint must be the worker Cc's endpoint on this PC");
    return text;
}

std::string cc_url_of(const Json& root) {
    auto text = text_at(root, "config", "ccUrl");
    const auto url = lapilli::url::parse(text);
    const bool plain = url && url->username.empty() && url->password.empty() && url->search.empty() && url->hash.empty() && (url->pathname.empty() || url->pathname == "/");
    if (!plain || !(url->protocol == "https:" || (url->protocol == "http:" && is_loopback(url->hostname)))) {
        fail("config.ccUrl must be https://<host>, or http:// on this PC, without a path");
    }
    while (text.ends_with('/')) text.pop_back();
    return text;
}

HealthCheck health_of(const Json& value, const std::string& at) {
    if (!value.is_object()) fail(at + " must be an object");
    only(value, at, {"url", "everySec"});
    HealthCheck out;
    out.url = text_at(value, at, "url");
    const auto url = lapilli::url::parse(out.url);
    if (!url || url->protocol != "http:" || !is_loopback(url->hostname) || !url->username.empty()) fail(at + ".url must be http:// on this PC");
    if (const auto every = value.find("everySec"); every != value.end()) {
        if (!every->is_number_integer() || every->get<long long>() < 1 || every->get<long long>() > 60) fail(at + ".everySec must be 1 to 60");
        out.every = std::chrono::seconds(every->get<long long>());
    }
    return out;
}

HarnessClose harness_close_of(const Json& value, const std::string& at) {
    if (!value.is_object()) fail(at + " must be an object");
    only(value, at, {"nexus", "store"});
    HarnessClose out{.nexus = text_at(value, at, "nexus"), .store = text_at(value, at, "store")};
    if (!node_path::is_absolute(out.nexus) || !node_path::is_absolute(out.store)) fail(at + " must have absolute paths");
    if (lapilli::process::is_shell_script_name(out.nexus)) fail(at + ".nexus must not be a .cmd or .bat");
    return out;
}

/** `{inputFile.<name>}` and nothing else. */
bool is_text_file(std::string_view pattern) {
    if (!pattern.starts_with(kOpenFile) || !pattern.ends_with('}')) return false;
    const auto name = pattern.substr(kOpenFile.size(), pattern.size() - kOpenFile.size() - 1);
    return !name.empty() && name.size() <= 64 && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

ProductEntry product_of(const Json& value, const std::string& at) {
    if (!value.is_object()) fail(at + " must be an object");
    only(value, at, {"service", "operation", "profile", "executable", "args", "cwd", "env", "passEnv", "describe", "health", "filesDir", "inputDir", "harnessClose"});
    ProductEntry out;
    out.service = token_at(value, at, "service");
    out.operation = token_at(value, at, "operation");
    out.profile = token_at(value, at, "profile");
    out.executable = text_at(value, at, "executable");
    if (!node_path::is_absolute(out.executable)) fail(at + ".executable must be an absolute path");
    if (lapilli::process::is_shell_script_name(out.executable)) fail(at + ".executable must not be a .cmd or .bat");
    out.args = texts_at(value, at, "args");
    out.cwd = text_at(value, at, "cwd");
    if (!node_path::is_absolute(out.cwd)) fail(at + ".cwd must be an absolute path");
    for (auto& [name, content] : map_at(value, at, "env")) out.env.emplace_back(name, content);
    out.pass_env = texts_at(value, at, "passEnv");
    out.describe = map_at(value, at, "describe");
    if (out.describe.contains("executableSha256")) fail(at + ".describe.executableSha256 is measured, not written here");
    if (const auto health = value.find("health"); health != value.end()) out.health = health_of(*health, at + ".health");
    if (const auto close = value.find("harnessClose"); close != value.end()) out.harness_close = harness_close_of(*close, at + ".harnessClose");
    const bool named = std::any_of(out.args.begin(), out.args.end(), [](const std::string& each) { return each.find(kFilesDir) != std::string::npos; });
    if (value.contains("filesDir")) {
        out.files_dir = text_at(value, at, "filesDir");
        if (!node_path::is_absolute(out.files_dir)) fail(at + ".filesDir must be an absolute path");
    }
    if (named != !out.files_dir.empty()) fail(at + ": filesDir and {filesDir} in args go together");
    bool kept = false;
    for (const auto& pattern : out.args) {
        if (pattern.find(kOpenFile) == std::string::npos) continue;
        // The name becomes the file's, and the path is an argument of its own.
        if (!is_text_file(pattern)) fail(at + ".args: {inputFile.<name>} must be a whole argument, its name 1 to 64 of a-z, A-Z, 0-9, _ and -");
        kept = true;
    }
    if (value.contains("inputDir")) {
        out.input_dir = text_at(value, at, "inputDir");
        if (!node_path::is_absolute(out.input_dir)) fail(at + ".inputDir must be an absolute path");
    }
    if (kept != !out.input_dir.empty()) fail(at + ": inputDir and {inputFile.<name>} in args go together");
    return out;
}

RunBranch run_branch_of(const Json& value, const std::string& at) {
    if (!value.is_object()) fail(at + " must be an object");
    only(value, at, {"repository", "remote", "reportSec"});
    RunBranch out;
    out.repository = text_at(value, at, "repository");
    if (!node_path::is_absolute(out.repository)) fail(at + ".repository must be an absolute path");
    if (value.contains("remote")) out.remote = token_at(value, at, "remote", 64);
    if (out.remote.starts_with('-') || out.remote.find(':') != std::string::npos) fail(at + ".remote must be the name of a remote");
    if (const auto every = value.find("reportSec"); every != value.end()) {
        if (!every->is_number_integer() || every->get<long long>() < 5 || every->get<long long>() > 120) fail(at + ".reportSec must be 5 to 120");
        out.report_every = std::chrono::seconds(every->get<long long>());
    }
    return out;
}

std::string input_text(const Json& value, const std::string& name) {
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (!value.is_string()) fail("input." + name + " must be a string, an integer or a boolean");
    auto out = value.get<std::string>();
    if (has_control(out)) fail("input." + name + " has a control character");
    return out;
}

} // namespace

Config parse_config(std::string_view text) {
    const auto root = parse(text, "config");
    only(root, "config", {"workerEndpoint", "ccUrl", "runBranch", "products", "logDir"});
    Config out;
    const int ways = static_cast<int>(root.contains("workerEndpoint")) + static_cast<int>(root.contains("ccUrl")) + static_cast<int>(root.contains("runBranch"));
    if (ways != 1) fail("config must have one of workerEndpoint, ccUrl and runBranch");
    if (root.contains("ccUrl")) out.cc_url = cc_url_of(root);
    else if (root.contains("runBranch")) out.run_branch = run_branch_of(root.at("runBranch"), "config.runBranch");
    else out.worker_endpoint = worker_endpoint_of(root);
    if (root.contains("logDir")) {
        out.log_dir = text_at(root, "config", "logDir");
        if (!node_path::is_absolute(out.log_dir)) fail("config.logDir must be an absolute path");
    }
    const auto products = root.find("products");
    if (products == root.end() || !products->is_array() || products->empty() || products->size() > kMaxProducts) fail("config.products must be a list of 1 to 200 products");
    std::set<std::string> seen;
    for (std::size_t i = 0; i < products->size(); ++i) {
        auto product = product_of((*products)[i], "config.products[" + std::to_string(i) + "]");
        // The allowed letters do not hold a line break, so the three cannot run into each other.
        if (!seen.insert(product.service + "\n" + product.operation + "\n" + product.profile).second) {
            fail("config.products[" + std::to_string(i) + "]: the same service, operation and profile twice");
        }
        out.products.push_back(std::move(product));
    }
    return out;
}

Order parse_order(std::string_view text) {
    const auto root = parse(text, "order");
    only(root, "order", {"schemaVersion", "attemptId", "ledgerEpoch", "service", "operation", "profile", "target"});
    if (root.value("schemaVersion", Json()) != Json(1)) fail("order.schemaVersion must be 1");
    Order out;
    out.attempt_id = token_at(root, "order", "attemptId");
    out.ledger_epoch = token_at(root, "order", "ledgerEpoch", 64);
    out.service = token_at(root, "order", "service");
    out.operation = token_at(root, "order", "operation");
    out.profile = token_at(root, "order", "profile");
    out.target = token_at(root, "order", "target");
    return out;
}

const ProductEntry* find_product(const Config& config, const Order& order) {
    const auto it = std::find_if(config.products.begin(), config.products.end(),
                                 [&](const ProductEntry& each) { return each.service == order.service && each.operation == order.operation && each.profile == order.profile; });
    return it == config.products.end() ? nullptr : &*it;
}

std::vector<std::string> make_arguments(const ProductEntry& product, const Json& input, const std::string& files_dir, const KeepText& keep_text) {
    if (!input.is_object()) fail("input must be an object");
    std::vector<std::string> out;
    std::set<std::string> used;
    for (auto pattern : product.args) {
        if (is_text_file(pattern)) {
            const auto name = pattern.substr(kOpenFile.size(), pattern.size() - kOpenFile.size() - 1);
            const auto value = input.find(name);
            if (value == input.end() || !value->is_string()) fail("input." + name + " is needed, as a string");
            if (!keep_text) fail("input." + name + " has no place for its file");
            out.push_back(keep_text(name, value->get<std::string>()));
            used.insert(name);
            continue;
        }
        // Before the input goes in, so that a value cannot name the folder.
        for (auto at = pattern.find(kFilesDir); at != std::string::npos; at = pattern.find(kFilesDir, at + files_dir.size())) pattern.replace(at, kFilesDir.size(), files_dir);
        std::string made;
        std::size_t at = 0;
        for (auto open = pattern.find(kOpen); open != std::string::npos; open = pattern.find(kOpen, at)) {
            const auto close = pattern.find('}', open);
            if (close == std::string::npos) break;
            auto name = pattern.substr(open + kOpen.size(), close - open - kOpen.size());
            const bool optional = name.ends_with('?');
            if (optional) name.pop_back();
            const auto value = input.find(name);
            if (value == input.end() && !optional) fail("input." + name.substr(0, 64) + " is needed");
            const auto text = value == input.end() ? std::string() : input_text(*value, name);
            made += pattern.substr(at, open - at);
            // At the start of an argument a value could pass for an option of the product.
            if (made.empty() && text.starts_with('-')) fail("input." + name + " must not start with -");
            made += text;
            used.insert(name);
            at = close + 1;
        }
        out.push_back(made + pattern.substr(at));
    }
    for (const auto& [name, unused] : input.items()) {
        if (!used.contains(name)) fail("input." + name.substr(0, 64) + " is not used by this product");
    }
    return out;
}

lapilli::process::EnvList product_env(const ProductEntry& product, const lapilli::process::EnvList& own) {
    static constexpr std::array<std::string_view, 24> kSystem{"PATH", "HOME", "USER", "LOGNAME", "LANG", "LC_ALL", "LC_CTYPE", "TZ", "TMPDIR", "TEMP", "TMP", "SHELL", "SYSTEMROOT", "SYSTEMDRIVE",
        "WINDIR", "COMSPEC", "PATHEXT", "USERPROFILE", "USERNAME", "APPDATA", "LOCALAPPDATA", "PROGRAMDATA", "PROGRAMFILES", "NUMBER_OF_PROCESSORS"};
    lapilli::process::EnvList out;
    const auto put = [&out](const std::string& name, const std::string& value) {
        const auto upper = lapilli::text::ascii_upper(name);
        std::erase_if(out, [&](const auto& each) { return lapilli::text::ascii_upper(each.first) == upper; });
        out.emplace_back(name, value);
    };
    for (const auto& [name, value] : own) {
        const auto upper = lapilli::text::ascii_upper(name);
        const bool wanted = std::find(kSystem.begin(), kSystem.end(), upper) != kSystem.end() ||
                            std::any_of(product.pass_env.begin(), product.pass_env.end(), [&](const std::string& each) { return lapilli::text::ascii_upper(each) == upper; });
        if (wanted) put(name, value);
    }
    for (const auto& [name, value] : product.env) put(name, value);
    return out;
}

} // namespace excubitor::session_run
