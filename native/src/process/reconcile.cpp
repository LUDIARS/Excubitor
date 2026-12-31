// Domain: service-startup
#include "common/local_redis.hpp"
#include "process/reconcile.hpp"

#include "process/instances.hpp"
#include "process/native_exec.hpp"
#include "process/port_rules.hpp"

#include <algorithm>
#include <exception>
#include <map>

namespace excubitor::process {
namespace {

struct Candidate {
    std::string code;
    long long port = 0;
    const lapilli::Json* service = nullptr;
};

std::string code_of(const lapilli::Json& service) {
    const auto found = service.find("code");
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

const lapilli::Json& services_of(const lapilli::Json& catalog) {
    static const lapilli::Json empty = lapilli::Json::array();
    const auto found = catalog.find("services");
    return found != catalog.end() && found->is_array() ? *found : empty;
}

void warn(const PortAdoptionDeps& deps, const std::string& message) {
    if (deps.warn) deps.warn(message);
}

/**
 * A port declared by more than one catalog entry cannot say whose listener it is; adopting it
 * under an arbitrary code would hand stop/restart of the wrong service.
 */
std::vector<Candidate> port_adoption_candidates(const lapilli::Json& catalog, const std::set<std::string>& process_codes,
                                                const std::function<bool(const std::string&)>& managed) {
    std::map<long long, std::set<std::string>> declarations;
    for (const lapilli::Json& service : services_of(catalog)) {
        const std::string code = code_of(service);
        if (!process_codes.count(code)) continue;
        for (const ManagedPort& declaration : managed_ports_for_service(service)) declarations[declaration.port].insert(code);
    }
    std::vector<Candidate> out;
    for (const lapilli::Json& service : services_of(catalog)) {
        const std::string code = code_of(service);
        if (!process_codes.count(code) || managed(code) || code==local_redis::code) continue;
        for (const ManagedPort& declaration : managed_ports_for_service(service)) {
            if (declarations[declaration.port].size() == 1) out.push_back({code, declaration.port, &service});
        }
    }
    return out;
}

/** Several live owners (SO_REUSEPORT and the like) are ambiguous: none is chosen. */
std::optional<long long> sole_live_pid(const std::vector<long long>& pids, const std::function<bool(long long)>& is_alive) {
    std::vector<long long> live;
    for (long long pid : pids) {
        if (is_alive(pid) && std::find(live.begin(), live.end(), pid) == live.end()) live.push_back(pid);
    }
    if (live.size() != 1) return std::nullopt;
    return live.front();
}

const PortListener* listener_on(const std::vector<PortListener>& listeners, long long port) {
    for (const PortListener& listener : listeners) {
        if (listener.port == port) return &listener;
    }
    return nullptr;
}

bool is_native(const lapilli::Json& service) {
    const auto runtime = service.find("runtime");
    return runtime != service.end() && runtime->is_string() && runtime->get<std::string>() == "native";
}

} // namespace

bool native_owner_matches(const lapilli::Json& service, long long pid, const std::optional<std::string>& recorded,
                          const std::function<std::optional<std::string>(long long)>& executable) {
    if (!is_native(service)) return true;
    const auto declared = native_exec_of(service);
    const auto live = executable ? executable(pid) : std::nullopt;
    if (!declared || !live || !same_executable_path(*live, *declared)) return false;
    return !recorded || same_executable_path(*live, *recorded);
}

void adopt_declared_port_owners(const lapilli::Json& catalog, const std::set<std::string>& process_codes,
                                ReconcileResult& result, const PortAdoptionDeps& deps) {
    const std::vector<Candidate> candidates = port_adoption_candidates(catalog, process_codes, deps.managed);
    if (candidates.empty()) return;

    std::vector<PortListener> listeners;
    try {
        listeners = deps.listeners();
    } catch (const std::exception& error) {
        // The port scan is a fallback; the pid reconciliation result stands without it.
        warn(deps, std::string("could not scan listeners while reconciling: ") + error.what());
        return;
    }

    std::set<std::string> adopted_codes;
    std::set<long long> adopted_pids;
    for (const Candidate& service : candidates) {
        if (adopted_codes.count(service.code) || deps.managed(service.code)) continue;
        // tailscaled forwarding a tailscale_serve service is not the service: stopping it cuts the tailnet.
        const std::vector<PortListener> own = listeners_for_service(*service.service, listeners);
        const PortListener* listener = listener_on(own, service.port);
        const auto pid = sole_live_pid(listener ? listener->pids : std::vector<long long>{}, deps.is_alive);
        if (!pid || adopted_pids.count(*pid) || deps.pid_managed(*pid)) continue;
        std::optional<Identity> identity;
        try {
            identity = deps.identity(*pid);
        } catch (const std::exception& error) {
            warn(deps, "could not read listener identity while reconciling " + service.code + ": " + error.what());
            continue;
        }
        // Another lifecycle request may have taken the service or pid while the identity was read.
        if (!identity || identity->pid != *pid || deps.managed(service.code) || deps.pid_managed(*pid)) continue;
        std::optional<ProcessDescription> description;
        try {
            if (deps.describe) description = deps.describe(*pid);
        } catch (const std::exception& error) {
            warn(deps, "could not read listener name while reconciling " + service.code + ": " + error.what());
        }
        if (is_container_port_forwarder(description)) {
            // A container forwarder is not the service: stop/restart would take every container down.
            warn(deps, "skipped a container port forwarder while reconciling " + service.code);
            continue;
        }
        // runtime native: only a listener running the declared executable is the service.
        if (!native_owner_matches(*service.service, *pid, std::nullopt, deps.executable)) {
            warn(deps, "left a listener unmanaged that does not run the declared executable: " + service.code);
            continue;
        }
        bool still_owns_port = false;
        try {
            const std::vector<PortListener> refreshed = listeners_for_service(*service.service, deps.listeners());
            still_owns_port = std::any_of(refreshed.begin(), refreshed.end(), [&](const PortListener& entry) {
                return entry.port == service.port && std::find(entry.pids.begin(), entry.pids.end(), *pid) != entry.pids.end();
            });
        } catch (const std::exception& error) {
            warn(deps, "could not confirm listener ownership while reconciling " + service.code + ": " + error.what());
            continue;
        }
        // The first scan can go stale while the identity is read: the same pid must hold the same port again.
        if (!still_owns_port || !deps.is_alive(*pid) || deps.managed(service.code) || deps.pid_managed(*pid) ||
            adopted_pids.count(*pid)) {
            continue;
        }
        // Persist first: a failed write must not leave an adoption that vanishes on the next restart.
        deps.persist(service.code, *identity);
        if (is_native(*service.service) && deps.persist_executable) {
            if (const auto live = deps.executable ? deps.executable(*pid) : std::nullopt) deps.persist_executable(service.code, *live);
        }
        deps.adopt(service.code, *identity);
        adopted_codes.insert(service.code);
        adopted_pids.insert(*pid);
        warn(deps, "adopted a running service that had no usable pid record: " + service.code);
        result.adopted_by_port.push_back(service.code);
    }
}

PortAdoptionDeps default_port_adoption_deps(ProcessRegistry& registry, db::Database& database) {
    PortAdoptionDeps deps;
    deps.listeners = [] { return list_listeners(); };
    deps.is_alive = [](long long pid) { return is_pid_alive(pid); };
    deps.identity = [](long long pid) { return read_identity(pid); };
    deps.adopt = [&registry](const std::string& code, const Identity& identity) { registry.adopt(code, identity); };
    deps.managed = [&registry](const std::string& code) { return registry.is_managed(code); };
    deps.pid_managed = [&registry](long long pid) { return registry.is_pid_managed(pid); };
    deps.persist = [&database](const std::string& code, const Identity& identity) {
        persist_adopted_identity(database, code, identity);
    };
    deps.describe = [](long long pid) { return describe_process(pid); };
    deps.executable = [](long long pid) { return process_executable_path(pid); };
    deps.persist_executable = [&database](const std::string& code, const std::string& executable) {
        record_instance_executable(database, code, executable);
    };
    return deps;
}

ReconcileResult reconcile_processes(const lapilli::Json& catalog, ProcessRegistry& registry, db::Database& database,
                                    const PortAdoptionDeps& deps) {
    std::set<std::string> process_codes;
    std::map<std::string, const lapilli::Json*> by_code;
    for (const lapilli::Json& service : services_of(catalog)) {
        const auto runtime = service.find("runtime");
        if (runtime != service.end() && runtime->is_string() && is_local_process_runtime(runtime->get<std::string>())) {
            process_codes.insert(code_of(service));
            by_code[code_of(service)] = &service;
        }
    }

    ReconcileResult result;
    for (const PersistedInstance& row : reconcile_candidates(database)) {
        if (!process_codes.count(row.code)) continue; // docker and the like: the scanner's
        std::optional<Identity> identity;
        if (row.pid && *row.pid > 0 && row.started_at && *row.started_at != 0 && deps.is_alive(*row.pid)) {
            const IdentityCheck check = check_identity(*row.pid, *row.started_at);
            if (check.result == IdentityCheck::Result::ok) identity = check.identity;
        }
        // A forwarder an older version adopted is not re-adopted, record or not.
        bool forwarder = false;
        if (identity) {
            try {
                forwarder = is_container_port_forwarder(deps.describe ? deps.describe(identity->pid) : std::nullopt);
            } catch (const std::exception&) {
                forwarder = false;
            }
        }
        // runtime native: pid, creation time and executable must all still match.
        if (identity && !native_owner_matches(*by_code[row.code], identity->pid, row.executable, deps.executable)) {
            if (deps.warn) deps.warn("the recorded process of " + row.code + " runs another executable; left unmanaged");
            identity.reset();
        }
        const auto managed_pid = registry.managed_pid(row.code);
        if (identity && !forwarder && (!registry.is_pid_managed(identity->pid) || managed_pid == identity->pid)) {
            // Persist before the in-memory adoption so DB/UI never lag behind lifecycle decisions.
            persist_adopted_identity(database, row.code, *identity);
            registry.adopt(row.code, *identity);
            result.adopted.push_back(row.code);
        } else {
            mark_instance_crashed(database, row.code);
            result.crashed.push_back(row.code);
        }
    }

    adopt_declared_port_owners(catalog, process_codes, result, deps);
    return result;
}

} // namespace excubitor::process
