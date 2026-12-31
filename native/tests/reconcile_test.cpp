// Domain: service-startup
// Stage 3b: adoptDeclaredPortOwners (transcribed from src/process/reconcile-port-adoption.test.ts),
// the port rules (container-forwarder.test.ts, tailscale-serve, catalog/ports.ts), the
// registry's validate, and the service_instances SQL against an in-memory database.
#include "lapilli/test/check.hpp"

#include "db/sqlite.hpp"
#include "process/instances.hpp"
#include "process/port_rules.hpp"
#include "process/reconcile.hpp"
#include "process/registry.hpp"

#include <lapilli/json.hpp>

#include <deque>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace pr = excubitor::process;
namespace db = excubitor::db;
using lapilli::Json;

namespace {

constexpr pr::EpochMs kStartedAt = 1786320000000; // 2026-08-10T00:00:00.000Z

Json catalog_with(const std::string& services) {
    return *lapilli::json::try_parse("{\"services\":" + services + "}");
}

struct Recorder {
    std::vector<std::pair<std::string, pr::Identity>> adopted;
    std::vector<std::pair<std::string, pr::Identity>> persisted;
};

pr::PortAdoptionDeps deps_for(Recorder& recorder) {
    pr::PortAdoptionDeps deps;
    deps.listeners = [] { return std::vector<pr::PortListener>{{11111, {32456}, {}, {}}}; };
    deps.is_alive = [](long long) { return true; };
    deps.identity = [](long long pid) { return std::optional<pr::Identity>(pr::Identity{pid, kStartedAt}); };
    deps.adopt = [&recorder](const std::string& code, const pr::Identity& identity) {
        recorder.adopted.emplace_back(code, identity);
    };
    deps.managed = [](const std::string&) { return false; };
    deps.pid_managed = [](long long) { return false; };
    deps.persist = [&recorder](const std::string& code, const pr::Identity& identity) {
        recorder.persisted.emplace_back(code, identity);
    };
    return deps;
}

std::vector<std::string> run_adoption(const std::string& services, const std::set<std::string>& codes,
                                      const pr::PortAdoptionDeps& deps) {
    pr::ReconcileResult result;
    pr::adopt_declared_port_owners(catalog_with(services), codes, result, deps);
    return result.adopted_by_port;
}

using Codes = std::vector<std::string>;

} // namespace

LAPILLI_TEST("adopts a live process holding the declared port when no pid record survived") {
    Recorder recorder;
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps_for(recorder)) ==
                  Codes{"concordia"});
    LAPILLI_CHECK_EQ(recorder.adopted.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(recorder.adopted[0].second.pid, 32456LL);
    LAPILLI_CHECK_EQ(recorder.persisted.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(recorder.persisted[0].second.started_at, kStartedAt);
}

LAPILLI_TEST("does not adopt a container runtime port forwarder") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.describe = [](long long) {
        return std::optional<pr::ProcessDescription>(
            pr::ProcessDescription{"OrbStack", "/Applications/OrbStack.app/Contents/MacOS/OrbStack"});
    };
    LAPILLI_CHECK(run_adoption(R"([{"code":"cernere","port":11111}])", {"cernere"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
    LAPILLI_CHECK(recorder.persisted.empty());
}

LAPILLI_TEST("does not adopt tailscaled forwarding a tailscale_serve service") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.listeners = [] {
        return std::vector<pr::PortListener>{
            {17861, {7532}, {"tailscaled.exe"}, {{"100.64.0.10", 7532, std::string("tailscaled.exe")}}}};
    };
    LAPILLI_CHECK(run_adoption(R"([{"code":"figmentum-audio-web","port":17861,"tailscale_serve":true}])",
                               {"figmentum-audio-web"}, deps)
                      .empty());
    LAPILLI_CHECK(recorder.adopted.empty());
    LAPILLI_CHECK(recorder.persisted.empty());
}

LAPILLI_TEST("still adopts a real service when the process name is readable") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.describe = [](long long) {
        return std::optional<pr::ProcessDescription>(pr::ProcessDescription{"node", "node --run dev"});
    };
    LAPILLI_CHECK(run_adoption(R"([{"code":"cernere","port":11111}])", {"cernere"}, deps) == Codes{"cernere"});
}

LAPILLI_TEST("leaves an already managed service alone") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.managed = [](const std::string&) { return true; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("ignores a declared port that nobody is listening on") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.listeners = [] { return std::vector<pr::PortListener>{{4240, {1}, {}, {}}}; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("skips a dead pid reported by the listener scan") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.is_alive = [](long long) { return false; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("survives a listener scan failure without adopting anything") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    std::vector<std::string> warnings;
    deps.listeners = []() -> std::vector<pr::PortListener> { throw std::runtime_error("netstat unavailable"); };
    deps.warn = [&warnings](const std::string& message) { warnings.push_back(message); };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
    LAPILLI_CHECK_EQ(warnings.size(), std::size_t{1});
}

LAPILLI_TEST("ignores services that declare no port") {
    Recorder recorder;
    LAPILLI_CHECK(run_adoption(R"([{"code":"hora-app"}])", {"hora-app"}, deps_for(recorder)).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("uses ports declared through the managed ports collection") {
    Recorder recorder;
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","ports":[{"role":"control","port":11111}]}])", {"concordia"},
                               deps_for(recorder)) == Codes{"concordia"});
    LAPILLI_CHECK_EQ(recorder.adopted.at(0).second.pid, 32456LL);
}

LAPILLI_TEST("does not guess when multiple services declare the same port") {
    Recorder recorder;
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111},{"code":"concordia-develop","port":11111}])",
                               {"concordia", "concordia-develop"}, deps_for(recorder))
                      .empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("does not guess when a legacy port conflicts with a managed ports entry") {
    Recorder recorder;
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111},{"code":"other","ports":[{"role":"api","port":11111}]}])",
                               {"concordia", "other"}, deps_for(recorder))
                      .empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("does not guess when multiple live processes own the declared port") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.listeners = [] { return std::vector<pr::PortListener>{{11111, {32456, 32457}, {}, {}}}; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("does not adopt a pid already managed under another service") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.pid_managed = [](long long pid) { return pid == 32456; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("does not assign one pid to multiple service codes") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.listeners = [] { return std::vector<pr::PortListener>{{11111, {32456}, {}, {}}, {11112, {32456}, {}, {}}}; };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111},{"code":"other","port":11112}])",
                               {"concordia", "other"}, deps) == Codes{"concordia"});
    LAPILLI_CHECK_EQ(recorder.adopted.size(), std::size_t{1});
}

LAPILLI_TEST("does not overwrite a service managed while listener identity is being read") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    auto answers = std::make_shared<std::deque<bool>>(std::deque<bool>{false, false, true});
    deps.managed = [answers](const std::string&) {
        if (answers->empty()) return false;
        const bool value = answers->front();
        answers->pop_front();
        return value;
    };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.persisted.empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("contains an identity read failure to the affected candidate") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    deps.identity = [](long long) -> std::optional<pr::Identity> { throw std::runtime_error("access denied"); };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("does not adopt a stale listener PID that no longer owns the port") {
    Recorder recorder;
    auto deps = deps_for(recorder);
    auto calls = std::make_shared<int>(0);
    deps.listeners = [calls] {
        *calls += 1;
        return std::vector<pr::PortListener>{{11111, {*calls == 1 ? 32456LL : 99999LL}, {}, {}}};
    };
    LAPILLI_CHECK(run_adoption(R"([{"code":"concordia","port":11111}])", {"concordia"}, deps).empty());
    LAPILLI_CHECK(recorder.persisted.empty());
    LAPILLI_CHECK(recorder.adopted.empty());
}

LAPILLI_TEST("container forwarders are recognised by name or command line, not by a substring of a path") {
    const auto described = [](const char* name, const char* command_line) {
        return pr::is_container_port_forwarder(pr::ProcessDescription{name, command_line});
    };
    LAPILLI_CHECK(described("OrbStack Helper", ""));
    LAPILLI_CHECK(described("com.docker.backend.exe", "C:\\Program Files\\Docker\\Docker\\resources\\com.docker.backend.exe"));
    LAPILLI_CHECK(described("vpnkit.exe", "vpnkit.exe --ethernet"));
    LAPILLI_CHECK(described("docker-proxy", "/usr/bin/docker-proxy -proto tcp"));
    LAPILLI_CHECK(described("wslrelay.exe", "C:\\Windows\\System32\\wslrelay.exe --mode 1"));
    LAPILLI_CHECK(described("limactl", "limactl hostagent"));
    LAPILLI_CHECK(!described("node.exe", "node dist/server.js --vpnkit-like"));
    LAPILLI_CHECK(!described("node", "node myvpnkit.js"));
    // `^` is the start of the whole text in JS: a command line starting with "colima" does not match.
    LAPILLI_CHECK(!described("bash", "colima start"));
    LAPILLI_CHECK(!pr::is_container_port_forwarder(std::nullopt));
}

LAPILLI_TEST("tailscale addresses, serve bindings and the services that opt in") {
    LAPILLI_CHECK(pr::is_tailscale_address("100.64.0.10"));
    LAPILLI_CHECK(pr::is_tailscale_address("100.127.255.255"));
    LAPILLI_CHECK(!pr::is_tailscale_address("100.128.0.1"));
    LAPILLI_CHECK(!pr::is_tailscale_address("100.63.0.1"));
    LAPILLI_CHECK(pr::is_tailscale_address("[fd7a:115c:a1e0::10]"));
    LAPILLI_CHECK(pr::is_tailscale_address("FD7A:115C:A1E0::1%eth0"));
    LAPILLI_CHECK(!pr::is_tailscale_address("127.0.0.1"));
    LAPILLI_CHECK(!pr::is_tailscale_address("100.64.0"));
    LAPILLI_CHECK(!pr::is_tailscale_address("100.64.0.256"));
    LAPILLI_CHECK(pr::is_tailscale_serve_binding({"100.64.0.10", 7, std::string("tailscaled")}));
    LAPILLI_CHECK(!pr::is_tailscale_serve_binding({"127.0.0.1", 7, std::string("tailscaled.exe")}));
    LAPILLI_CHECK(!pr::is_tailscale_serve_binding({"100.64.0.10", 7, std::nullopt}));
    LAPILLI_CHECK(pr::uses_tailscale_serve(*lapilli::json::try_parse(R"({"tailscale_serve":true})")));
    LAPILLI_CHECK(pr::uses_tailscale_serve(Json(std::string(R"({"tailscale_serve":true})"))));
    LAPILLI_CHECK(!pr::uses_tailscale_serve(*lapilli::json::try_parse(R"({"tailscale_serve":"true"})")));
    LAPILLI_CHECK(!pr::uses_tailscale_serve(Json(std::string("not json"))));

    const Json service = *lapilli::json::try_parse(R"({"code":"x","tailscale_serve":true})");
    const std::vector<pr::PortListener> listeners{
        {17861, {7532, 900}, {"tailscaled.exe", "node.exe"},
         {{"100.64.0.10", 7532, std::string("tailscaled.exe")}, {"127.0.0.1", 900, std::string("node.exe")}}},
        {17862, {7532}, {"tailscaled.exe"}, {{"100.64.0.10", 7532, std::string("tailscaled.exe")}}},
        {3000, {5}, {}, {}}};
    const auto own = pr::listeners_for_service(service, listeners);
    LAPILLI_CHECK_EQ(own.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(own[0].port, 17861);
    LAPILLI_CHECK(own[0].pids == (std::vector<long long>{900}));
    LAPILLI_CHECK(own[0].process_names == (std::vector<std::string>{"node.exe"}));
    LAPILLI_CHECK_EQ(own[1].port, 3000);
    LAPILLI_CHECK_EQ(pr::listeners_for_service(Json::object(), listeners).size(), std::size_t{3});
}

LAPILLI_TEST("managed ports keep the first role per port in the catalog's order") {
    const auto ports = pr::managed_ports_for_service(*lapilli::json::try_parse(
        R"({"component":"api","port":3000,"frontend_port":3001,"backend_port":3000,
            "ports":[{"role":"control","port":3002,"env":"CONTROL_PORT"},{"role":"dup","port":3001}]})"));
    LAPILLI_CHECK_EQ(ports.size(), std::size_t{3});
    LAPILLI_CHECK_EQ(ports[0].role, std::string("api"));
    LAPILLI_CHECK_EQ(ports[1].role, std::string("frontend"));
    LAPILLI_CHECK_EQ(ports[2].role, std::string("control"));
    LAPILLI_CHECK_EQ(ports[2].env.value_or(""), std::string("CONTROL_PORT"));
    LAPILLI_CHECK_EQ(pr::managed_ports_for_service(*lapilli::json::try_parse(R"({"port":null,"component":null,"backend_port":4})")).at(0).role,
                     std::string("backend"));
}

LAPILLI_TEST("registry validate keeps unreadable adoptions and drops exited or recycled ones") {
    pr::IdentityCheck::Result next = pr::IdentityCheck::Result::ok;
    std::vector<std::string> crashed;
    pr::ProcessRegistry registry({[&next](long long, pr::EpochMs) { return pr::IdentityCheck{next, {}}; },
                                  [&crashed](const std::string& code) { crashed.push_back(code); }});
    registry.adopt("a", {10, kStartedAt});
    registry.adopt("a", {11, kStartedAt}); // ignored: already managed
    LAPILLI_CHECK_EQ(registry.managed_pid("a").value_or(0), 10LL);
    LAPILLI_CHECK(registry.is_pid_managed(10));
    LAPILLI_CHECK(!registry.is_pid_managed(11));
    LAPILLI_CHECK(registry.desired("a") == pr::ProcessRegistry::DesiredState::running);
    LAPILLI_CHECK(registry.validate("a"));
    next = pr::IdentityCheck::Result::unreadable;
    LAPILLI_CHECK(registry.validate("a"));
    LAPILLI_CHECK(registry.is_managed("a"));
    next = pr::IdentityCheck::Result::recycled;
    LAPILLI_CHECK(!registry.validate("a"));
    LAPILLI_CHECK(!registry.is_managed("a"));
    LAPILLI_CHECK(crashed == Codes{"a"});
    LAPILLI_CHECK(!registry.validate("missing"));
}

LAPILLI_TEST("registry validate never removes an adoption replaced while the identity was read") {
    pr::ProcessRegistry* self = nullptr;
    std::vector<std::string> crashed;
    pr::ProcessRegistry registry({[&self](long long, pr::EpochMs) {
                                      self->forget("a");
                                      self->adopt("a", {20, kStartedAt});
                                      return pr::IdentityCheck{pr::IdentityCheck::Result::exited, {}};
                                  },
                                  [&crashed](const std::string& code) { crashed.push_back(code); }});
    self = &registry;
    registry.adopt("a", {10, kStartedAt});
    LAPILLI_CHECK(registry.validate("a"));
    LAPILLI_CHECK_EQ(registry.managed_pid("a").value_or(0), 20LL);
    LAPILLI_CHECK(crashed.empty());
}

namespace {

void make_schema(db::Database& database) {
    database.exec(
        "CREATE TABLE services (id TEXT PRIMARY KEY, code TEXT NOT NULL UNIQUE, name TEXT NOT NULL, catalog_snapshot TEXT NOT NULL, "
        "is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), "
        "updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000));"
        "CREATE TABLE service_instances (id TEXT PRIMARY KEY, service_id TEXT NOT NULL REFERENCES services(id), host_id TEXT, "
        "pid INTEGER, docker_id TEXT, state TEXT NOT NULL DEFAULT 'unknown', last_seen_at INTEGER, started_at INTEGER, "
        "exit_code INTEGER, git_branch TEXT, git_hash TEXT, git_dirty INTEGER, package_version TEXT, port INTEGER, extra TEXT, "
        "created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000));"
        "INSERT INTO services (id, code, name, catalog_snapshot) VALUES "
        "('s1','alive','alive','{}'),('s2','dead','dead','{}'),('s3','docker','docker','{}'),('s4','fresh','fresh','{}');");
}

Json row_of(db::Database& database, const std::string& code) {
    const auto rows = database.all(
        "SELECT si.state, si.pid, si.started_at, si.exit_code FROM service_instances si JOIN services s ON s.id = si.service_id "
        "WHERE s.code = ?1",
        {code});
    if (rows.empty()) return nullptr;
    Json out = Json::object();
    out["state"] = db::as_text(rows[0][0]).value_or("");
    const auto pid = db::as_integer(rows[0][1]);
    out["pid"] = pid ? Json(*pid) : Json(nullptr);
    const auto started = db::as_integer(rows[0][2]);
    out["started_at"] = started ? Json(*started) : Json(nullptr);
    const auto exit_code = db::as_integer(rows[0][3]);
    out["exit_code"] = exit_code ? Json(*exit_code) : Json(nullptr);
    return out;
}

} // namespace

LAPILLI_TEST("service_instances: persist, crash and status writes match the Node SQL") {
    db::Database database(":memory:", true);
    make_schema(database);
    LAPILLI_CHECK(row_of(database, "fresh").is_null());
    pr::persist_adopted_identity(database, "fresh", {77, kStartedAt});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(row_of(database, "fresh")),
                     std::string(R"({"state":"running","pid":77,"started_at":1786320000000,"exit_code":null})"));
    pr::update_instance_status(database, "fresh", "crashed", std::nullopt, 3);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(row_of(database, "fresh")),
                     std::string(R"({"state":"crashed","pid":null,"started_at":1786320000000,"exit_code":3})"));
    pr::update_instance_status(database, "fresh", "pending", 88, std::nullopt, 1234);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(row_of(database, "fresh")),
                     std::string(R"({"state":"pending","pid":88,"started_at":1234,"exit_code":null})"));
    pr::mark_instance_crashed(database, "fresh");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(row_of(database, "fresh")),
                     std::string(R"({"state":"crashed","pid":null,"started_at":1234,"exit_code":null})"));
    // The row is created once and reused.
    LAPILLI_CHECK_EQ(database.all("SELECT count(*) FROM service_instances").at(0).at(0), db::Value(std::int64_t{1}));
}

LAPILLI_TEST("reconcile_processes re-adopts live matching rows and crashes the rest") {
    db::Database database(":memory:", true);
    make_schema(database);
    const long long self = []() -> long long {
        const auto identity = pr::read_identity(
#ifdef _WIN32
            static_cast<long long>(::GetCurrentProcessId())
#else
            static_cast<long long>(::getpid())
#endif
        );
        return identity ? identity->pid : 0;
    }();
    LAPILLI_CHECK(self > 0);
    const auto started = pr::read_identity(self)->started_at;
    pr::persist_adopted_identity(database, "alive", {self, started});
    pr::persist_adopted_identity(database, "dead", {0x7ffffff0LL, started});
    pr::persist_adopted_identity(database, "docker", {self, started});

    pr::ProcessRegistry registry;
    Recorder recorder;
    auto deps = pr::default_port_adoption_deps(registry, database);
    deps.listeners = [] { return std::vector<pr::PortListener>{}; };
    deps.describe = [](long long) { return std::optional<pr::ProcessDescription>(pr::ProcessDescription{"node", "node x"}); };
    const Json catalog = catalog_with(
        R"([{"code":"alive","runtime":"node"},{"code":"dead","runtime":"python"},{"code":"docker","runtime":"docker"}])");
    const pr::ReconcileResult result = pr::reconcile_processes(catalog, registry, database, deps);
    LAPILLI_CHECK(result.adopted == Codes{"alive"});
    LAPILLI_CHECK(result.crashed == Codes{"dead"});
    LAPILLI_CHECK(result.adopted_by_port.empty());
    LAPILLI_CHECK_EQ(registry.managed_pid("alive").value_or(0), self);
    LAPILLI_CHECK_EQ(row_of(database, "dead")["state"].get<std::string>(), std::string("crashed"));
    LAPILLI_CHECK(row_of(database, "dead")["pid"].is_null());
    LAPILLI_CHECK_EQ(row_of(database, "docker")["state"].get<std::string>(), std::string("running"));
}
