// Domain: startup-preflight
#include "preflight/preflight.hpp"

#include "catalog/root_catalog.hpp"
#include "catalog/yaml_js.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/service_port.hpp"
#include "preflight/env_checks.hpp"
#include "preflight/self_checks.hpp"
#include "preflight/service_checks.hpp"
#include "process/breakaway.hpp"
#include "process/port_rules.hpp"
#include "process/process_log.hpp"
#include "process/public_env.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "supervisor/launch.hpp"
#include "vault/vault_doc.hpp"

#include <algorithm>
#include <concepts>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>

namespace excubitor::preflight {
namespace {

CatalogReading read_catalog(const Context& context) {
    try {
        return {catalog::load_root_catalog(context.env, context.root_dir), {}};
    } catch (const catalog::CatalogError& error) {
        return {std::nullopt, error.what()};
    } catch (const catalog::YamlError& error) {
        return {std::nullopt, error.what()};
    } catch (const std::invalid_argument& error) {
        return {std::nullopt, error.what()};  // EXCUBITOR_PORT, a domain root.
    } catch (const std::exception&) {
        return {std::nullopt, "設定を読めない"};
    }
}

/** The values a start hands every service; none when the topology cannot be built (self.catalog reports it). */
Json read_provided(const env::Reader& env, const CatalogReading& reading) {
    if (!reading.loaded) return Json::object();
    const Json* global = fields::member(reading.loaded->catalog, "global");
    const Json* values = global == nullptr ? nullptr : fields::member(*global, "env");
    std::vector<std::string> warnings;
    try {
        return process::provided_env(values == nullptr ? Json::object() : *values,
                                     process::topology_from_catalog(reading.loaded->catalog, env, warnings));
    } catch (const std::invalid_argument&) {
        return Json::object();
    }
}

/** Runs one group of checks; what stops it is a gap in the check, not a verdict on the target. */
template <typename Run>
    requires std::invocable<Run>
void guarded(const char* id, Checks& out, Run run) {
    try {
        run();
    } catch (const std::exception&) {
        out.push_back({id, Status::unknown, "", "検査を続けられなかった"});
    }
}

/** What every service check shares. */
struct Reading {
    const Context& context;
    CatalogReading catalog;
    secrets::MasterKeys keys;
    secrets::ConfigStore config;
    vault::Vault vault;
    PortView ports;
    Json provided;

    explicit Reading(const Context& source)
        : context(source), catalog(read_catalog(source)), keys(source.env), config(source.env, keys),
          vault(secrets::vault_dir(source.env)), ports(source.ports()),
          provided(read_provided(source.env, catalog)) {}

    [[nodiscard]] const Json& services() const {
        static const Json kNone = Json::array();
        return catalog.loaded ? fields::list(catalog.loaded->catalog, "services") : kNone;
    }
    [[nodiscard]] const Json* find(const std::string& code) const {
        for (const Json& service : services()) {
            if (fields::text_or_empty(service, "code") == code) return &service;
        }
        return nullptr;
    }
};

/** Runtimes that report for themselves (external, library, ...) are never started from here. */
bool is_startable(const Json& service) {
    const std::string runtime = fields::text_or_empty(service, "runtime");
    return process::is_local_process_runtime(runtime) || runtime == "docker-compose" || runtime == "android";
}

std::vector<std::string> every_startable(const Json& services) {
    std::vector<std::string> codes{kSelf};
    for (const Json& service : services) {
        const std::string code = fields::text_or_empty(service, "code");
        if (code != kSelf && !fields::is_true(service, "disabled") && is_startable(service)) codes.push_back(code);
    }
    return codes;
}

/** The shared Vault's own entries, which no binding is needed for. */
std::function<std::optional<std::string>(const std::string&)> shared_secrets(const env::Reader& env) {
    const std::string dir = secrets::vault_dir(env);
    return [dir](const std::string& name) -> std::optional<std::string> {
        const auto doc = vault::read_vault(node_path::join(dir, "vault.json"));
        const auto entry = doc.entries.find(name);
        if (entry == doc.entries.end()) return std::nullopt;
        return vault::open_value(vault::DataKey(dir).get(), name, entry->at("sealed"));
    };
}

Target check_excubitor(Reading& reading, bool external) {
    Target target{Target::Kind::excubitor, kSelf, "", true, {}};
    const SelfSources self{reading.context.env,  reading.context.root_dir, reading.context.program_dir, reading.catalog,
                           reading.keys,         reading.config,           reading.vault,               reading.ports};
    guarded("self.check", target.checks, [&] { check_self(self, target.checks); });
    guarded("origin.config", target.checks, [&] {
        static const Json kNoSettings = Json::object();
        const Json* settings = fields::member(reading.config.value(), "settings");
        const Json& services = reading.services();
        check_origins({reading.context.env, reading.context.root_dir, reading.catalog.loaded ? &services : nullptr,
                       settings == nullptr ? kNoSettings : *settings, shared_secrets(reading.context.env), external,
                       reading.context.fetch},
                      target.checks);
    });
    return target;
}

Target unknown_service(const Reading& reading, const std::string& code) {
    Target target{Target::Kind::service, code, "", true, {}};
    if (!reading.catalog.loaded) {
        target.checks.push_back({"service.catalog", Status::fail, code, "catalog を読めない: " + reading.catalog.error});
        return target;
    }
    std::string message = "catalog に無い";
    for (const std::string& warning : reading.catalog.loaded->warnings) {
        if (warning.find(code) != std::string::npos) message += "。読み飛ばした宣言: " + warning;
    }
    target.checks.push_back({"service.catalog", Status::fail, code, message});
    return target;
}

/** dependency: against what is listening and what its own checks found (`checked`, start order). */
void check_dependencies(const Json& service, const Reading& reading, const std::map<std::string, Result>& checked,
                        Checks& out) {
    for (const Json& item : fields::list(service, "depends_on")) {
        const std::string code = item.is_string() ? item.get<std::string>() : std::string();
        const Json* dependency = reading.find(code);
        if (dependency == nullptr || fields::is_true(*dependency, "disabled")) {
            out.push_back({"dependency", Status::fail, code, dependency == nullptr ? "catalog に無い" : "無効になっている"});
            continue;
        }
        const auto listening = is_listening(*dependency, reading.ports);
        if (listening.value_or(false)) {
            out.push_back({"dependency", Status::ok, code, "待ち受け中 (持ち主が本人かは見ていない)"});
            continue;
        }
        const auto result = checked.find(code);
        if (result != checked.end() && result->second == Result::fail) {
            out.push_back({"dependency", Status::fail, code, "動いておらず、起動に足りない物がある"});
        } else {
            out.push_back({"dependency", Status::warn, code,
                           listening ? "動いていない。先に起動が要る" : "動いているか確かめられない。先に起動が要ることがある"});
        }
    }
}

Target check_service(const Json& service, Reading& reading, const std::map<std::string, Result>& checked, bool requested) {
    Target target{Target::Kind::service, fields::text_or_empty(service, "code"), fields::text_or_empty(service, "runtime"),
                  requested, {}};
    Checks& out = target.checks;
    out.push_back({"service.catalog", Status::ok, target.code, "ある"});
    guarded("launch.plan", out, [&] { check_launch(service, reading.context.env, out); });
    // An adb, compose or unknown runtime gets no injected environment here.
    if (process::is_local_process_runtime(target.runtime) || target.runtime == "docker-compose") {
        guarded("env.required", out, [&] { check_env(service, {reading.context.env, reading.config, reading.vault, reading.provided}, out); });
    }
    guarded("port.in_use", out, [&] { check_ports(service, reading.ports, out); });
    guarded("port.declared", out, [&] { check_declared_ports(service, reading.services(), out); });
    guarded("dependency", out, [&] { check_dependencies(service, reading, checked, out); });
    return target;
}

/** The backend's own port when it runs this check: the listing must show it to be trusted. */
int own_port(const env::Reader& env, const std::string& environment) {
    if (environment != "backend") return 0;
    try {
        return required_service_port(env.get("EXCUBITOR_PORT"));
    } catch (const std::invalid_argument&) {
        return 0;  // self.port reports it.
    }
}

} // namespace

bool is_valid_code(std::string_view code) noexcept {
    return !code.empty() && code.size() <= kMaxCodeLength &&
           std::ranges::none_of(code, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

Context process_context(std::string root_dir, std::string environment) {
    const env::Reader& env = env::process_reader();
    const int port = own_port(env, environment);
    return {env,
            std::move(root_dir),
            node_path::dirname(process::current_executable_path()),
            std::move(environment),
            [port] { return read_ports(port); },
            [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); }};
}

Report run(const Request& request, const Context& context) {
    Report report{process::iso_now(), context.environment, request.external, {}};
    Reading reading(context);
    const std::vector<std::string> codes = request.codes.empty() ? every_startable(reading.services()) : request.codes;
    const std::set<std::string> requested(codes.begin(), codes.end());
    if (requested.contains(kSelf)) report.targets.push_back(check_excubitor(reading, request.external));

    std::map<std::string, Result> checked;
    for (const std::string& code : supervisor::expand_with_dependencies(reading.services(), codes)) {
        if (code == kSelf) continue;
        const Json* service = reading.find(code);
        const bool asked = requested.contains(code);
        if (service == nullptr) {
            // A missing dependency is named by its dependent.
            if (asked) report.targets.push_back(unknown_service(reading, code));
            continue;
        }
        Target target = check_service(*service, reading, checked, asked);
        checked.emplace(code, result_of(target.checks));
        report.targets.push_back(std::move(target));
    }
    return report;
}

} // namespace excubitor::preflight
