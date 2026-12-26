// Domain: test-environment
// The backend's part that does operations, over real git repositories and the real queue: two services with a checkout each,
// a supervisor and a build of the test's.
#pragma once

#include "backend/chain_routes.hpp"
#include "backend/operation_routes.hpp"
#include "backend/update_routes.hpp"
#include "chain/node_chains.hpp"
#include "chain/service_lifecycle.hpp"
#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"
#include "operations/execute.hpp"
#include "operations/operation_chains.hpp"
#include "operations/peer_operations.hpp"
#include "operations/site_sources.hpp"
#include "support/fake_supervisor.hpp"
#include "support/git_repos.hpp"

#include <lapilli/test/check.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::test {

using lapilli::Json;
namespace be = excubitor::backend;
namespace lc = excubitor::local_control;
namespace ops = excubitor::operations;

inline Json parse(const std::string& text) { return lapilli::json::parse(text); }

/** What the supervisor says of a restart that went well. */
inline constexpr const char* kRestarted = R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","changed":true,"units":[
    {"name":"check","status":"succeeded","effect":"none"},{"name":"spawn","status":"succeeded","effect":"committed"}]}}})";

struct OperationSite {
    Repos repos;
    FakeEnv env;
    std::unique_ptr<db::SharedDatabase> database;
    be::CatalogState catalog;
    Supervisor supervisor;
    chain::HttpChains http;
    /** For other services; no one comes that way unless a test lets them in. */
    chain::NodeChains carriage{[](const portus::ChainKey&, portus::ChainEnvelope&, const portus::ChainUnit*) {}, [](int, const std::string&, const Json&) {}};
    /** What a request of another site asks before it runs; set before the first. */
    std::function<ops::Denial(const ops::Record&)> reauthorize = [](const ops::Record&) { return ops::Denial("not_asked_here"); };
    std::function<std::optional<federation::RemotePeer>(const std::string&)> find_peer = [](const std::string&) { return std::nullopt; };
    chain::LedgerLock lock{":memory:"};
    std::unique_ptr<chain::ChainLedger> ledger;
    std::unique_ptr<chain::ServiceChains> chains;
    std::unique_ptr<chain::ServiceLifecycle> lifecycle;
    /** What the supervisor says to a request that is no chain's: a restart of Excubitor itself. */
    std::function<Json(const lc::RequestInput&)> plain = [](const lc::RequestInput&) -> Json { throw std::runtime_error("the chain asks for units instead"); };
    lc::ServiceAdapter control{[this](const lc::RequestInput& input, const lc::ClientOptions&) { return plain(input); }};
    /** What is left of a restart of Excubitor itself once its backend is back. */
    std::function<void(ops::Record&, const std::string&, const std::atomic<bool>&, update::Progress&)> recover_self = [](ops::Record&, const std::string&, const std::atomic<bool>&, update::Progress&) {};
    std::unique_ptr<update::Checkouts> checkouts;
    std::unique_ptr<update::UpdateSteps> steps;
    update::WorkSlots slots;
    ops::Permits permits;
    ops::SiteTokens tokens;
    std::unique_ptr<ops::OperationStore> store;
    ops::ExecuteDeps execute;
    ops::AcceptDeps accept;
    std::unique_ptr<ops::OperationChains> operations;
    std::unique_ptr<ops::OperationRunner> runner;
    std::unique_ptr<be::Updates> updates;
    /** The routes have a copy: what a test adds counts only with add_routes(). */
    be::OperationRoutesDeps route_deps;
    std::unique_ptr<be::ApiRouter> router;
    std::mutex mutex;
    std::condition_variable changed;
    /** The build waits until this is set. */
    bool build_may_end = true;
    bool build_ok = true;
    int building = 0;

    OperationSite() {
        const std::string path = repos.dir.file("excubitor.sqlite");
        {
            db::Database created(path, true);
            db::ensure_excubitor_schema(created);
            created.exec("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
            created.exec("INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('a', 'alpha', 'A', '{}'), ('b', 'beta', 'B', '{}')");
            created.exec("INSERT INTO service_instances (id, service_id, host_id, state) VALUES ('i', 'a', 'h', 'running'), ('j', 'b', 'h', 'stopped')");
        }
        database = std::make_unique<db::SharedDatabase>(path);
        git(repos.dir.str(), {"clone", "-q", repos.dir.file("origin.git"), repos.dir.file("beta")});
        catalog.set(Json{{"services", Json::array({Json{{"code", "alpha"}, {"name", "A"}, {"cwd", repos.work}, {"build_command", "make alpha"}},
                                                   Json{{"code", "beta"}, {"name", "B"}, {"cwd", repos.dir.file("beta")}, {"build_command", "make beta"}},
                                                   Json{{"code", "twin"}, {"name", "T"}, {"cwd", repos.work + "/server"}},
                                                   Json{{"code", "concordia"}, {"name", "C"}},
                                                   Json{{"code", "excubitor"}, {"name", "E"}, {"cwd", repos.dir.file("other")}}})}});
        boot(std::nullopt);
    }
    /** What a start of the backend puts together. */
    void boot(const std::optional<std::string>& hash) {
        const auto log = [](int, const std::string&, const Json&) {};
        const auto now = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
        const auto new_id = [] { return lc::random_uuid(); };
        ledger = std::make_unique<chain::ChainLedger>(*database);
        chain::ServiceChainsDeps chain_deps;
        chain_deps.ledger = ledger.get();
        chain_deps.lock = &lock;
        chain_deps.send = [this](const portus::ChainOutgoing& frame) {
            if (!carriage.send(frame)) http.send(frame);
        };
        chain_deps.release = [this](const portus::ChainDestination& to) { carriage.release(to); };
        chain_deps.goes_on = [this](const portus::ChainRecord& chain) {
            ops::OperationStore asked_before(*database);
            return ops::OperationChains::goes_on(chain, asked_before);
        };
        chain_deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        chain_deps.now_ms = now;
        chain_deps.log = log;
        auto declared = ops::operation_chain_declarations();
        declared.push_back(ops::peer_operation_declaration());
        declared.push_back(ops::bundle_chain_declaration());
        chains = std::make_unique<chain::ServiceChains>(std::move(chain_deps), std::move(declared));
        chains->start();
        http.use(*chains);
        carriage.use(*chains);
        chain::ServiceLifecycleDeps lifecycle_deps;
        lifecycle_deps.request = [this](const lc::UnitRequest& request, const std::function<void(const Json&)>& units, const lc::ClientOptions& options) { return supervisor(request, units, options); };
        lifecycle_deps.log = log;
        lifecycle = std::make_unique<chain::ServiceLifecycle>(*chains, std::move(lifecycle_deps));
        supervisor.answer = [](const lc::UnitRequest&) { return parse(kRestarted); };

        checkouts = std::make_unique<update::Checkouts>(repos.dir.str());
        const process::ExecCapture exec = [this](const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds timeout, bool shell) {
            if (!command.starts_with("make")) return process::exec_capture(command, args, cwd, timeout, shell);
            std::unique_lock lock(mutex);
            ++building;
            changed.notify_all();
            changed.wait_for(lock, std::chrono::seconds(20), [&] { return build_may_end; });
            --building;
            return process::ExecResult{build_ok, build_ok ? 0 : 1, "built", "broken"};
        };
        steps = std::make_unique<update::UpdateSteps>(*checkouts, exec);
        store = std::make_unique<ops::OperationStore>(*database);
        execute.catalog = [this] { return catalog.get(); };
        execute.database = database.get();
        execute.store = store.get();
        execute.steps = steps.get();
        execute.control = &control;
        execute.exec = exec;
        execute.workspace_root = checkouts->workspace_root();
        execute.slots = &slots;
        execute.apply = {database.get(), steps.get(), &control, new_id, &slots};
        const auto occupies = [this](const ops::Record& operation) { return ops::occupancy_of(operation, *catalog.get(), repos.dir.str()); };
        ops::RunnerDeps runner_deps;
        runner_deps.database = database.get();
        runner_deps.store = store.get();
        runner_deps.permits = &permits;
        runner_deps.site_tokens = &tokens;
        runner_deps.execute = [this](const ops::Job& job) {
            // Concordia is not there: its site is only seen to have the token.
            if (job.operation.action == ops::kConcordiaSiteAction) {
                job.progress->enter("apply");
                const bool there = tokens.take(job.operation.id) == "secret-token";
                job.record({"apply", there, ""});
                return there ? ops::Outcome{} : ops::Outcome::failed("no token");
            }
            return ops::execute(job, execute);
        };
        runner_deps.recover_self = [this](ops::Record& operation, const std::string& expected, const std::atomic<bool>& stopping, update::Progress& units) { recover_self(operation, expected, stopping, units); };
        runner_deps.resumed = [this](const ops::Record& operation, const std::atomic<bool>& stopping) { return operations->resumed(operation, stopping); };
        runner_deps.slots = &slots;
        runner_deps.occupies = occupies;
        runner_deps.follower = [this](const std::string& id) { return operations->follower(id); };
        runner_deps.reauthorize = [this](const ops::Record& operation) { return reauthorize(operation); };
        runner_deps.find_peer = [this](const std::string& id) { return find_peer(id); };
        runner_deps.now_ms = now;
        runner_deps.log = log;
        runner = std::make_unique<ops::OperationRunner>(std::move(runner_deps));
        accept = {&env, database.get(), store.get(), runner.get(), &permits, &tokens, {steps.get(), exec, repos.dir.file("other")}, new_id, now};
        ops::OperationChainsDeps deps;
        deps.chains = chains.get();
        deps.lifecycle = lifecycle.get();
        deps.accept = accept;
        deps.slots = &slots;
        deps.occupies = occupies;
        deps.log = log;
        operations = std::make_unique<ops::OperationChains>(std::move(deps));
        runner->start(hash);

        route_deps.env = &env;
        route_deps.catalog = &catalog;
        route_deps.store = store.get();
        route_deps.accept = accept;
        route_deps.now_ms = now;
        route_deps.chains = &http;
        route_deps.operation_chains = operations.get();
        updates = std::make_unique<be::Updates>(be::UpdatesDeps{&catalog, checkouts.get(), now, 300000, log});
        add_routes();
    }
    /** Once more after a test changed route_deps. */
    void add_routes() {
        be::ApiRouterOptions options;
        options.log = [](int, const std::string&, const Json&) {};
        options.new_id = [] { return std::string("id"); };
        options.now_ms = [] { return 0LL; };
        router = std::make_unique<be::ApiRouter>(options);
        be::add_chain_routes(*router, http);
        be::add_operation_routes(*router, route_deps);
        be::add_update_routes(*router, *updates, {&catalog, checkouts.get(), database.get(), execute.apply, &http, operations.get(), accept});
    }
    /** The process ends. */
    void halt() {
        may_build(true);
        lifecycle->stop();
        runner.reset();
        chains->stop();
    }
    ~OperationSite() { halt(); }
    OperationSite(const OperationSite&) = delete;
    OperationSite& operator=(const OperationSite&) = delete;

    void may_build(bool may) {
        std::lock_guard lock(mutex);
        build_may_end = may;
        changed.notify_all();
    }
    void until_building(int count) {
        std::unique_lock lock(mutex);
        LAPILLI_CHECK(changed.wait_for(lock, std::chrono::seconds(20), [&] { return building == count; }));
    }

    be::LocalResponse call(const std::string& method, const std::string& path, const std::string& body = "", const std::string& query = "") {
        be::LocalRequest request;
        request.method = method;
        request.path = path;
        request.query = query;
        request.headers = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}, {"x-excubitor-actor", "tester"}};
        request.body = body;
        auto response = router->handle(request);
        LAPILLI_CHECK(response.has_value());
        return response ? std::move(*response) : be::LocalResponse{};
    }
    /** The status and either the chain's state or the error's code. */
    std::string ask(const std::string& chain, const std::string& body, const std::string& path = "/api/v1/operations") {
        const auto answer = call("POST", path, R"({"ctx":{"chain":")" + chain + R"(","call":"1","unitLimit":64,"waitMs":50},)" + body + "}");
        const Json said = parse(answer.body);
        std::string out = std::to_string(answer.status) + " ";
        if (said.contains("chainState")) return out + said["chainState"].get<std::string>();
        return out + said["error"]["code"].get<std::string>() + (said["error"]["retryable"] == true ? " later" : "");
    }
    Json ended(const std::string& chain) {
        for (int i = 0; i < 2000; ++i) {
            Json last = parse(call("GET", "/api/chains/" + chain + "/1", "", "afterSeq=0").body);
            if (last.value("chainState", "") != "pending") return last;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        LAPILLI_CHECK(false);
        return Json::object();
    }
};

/** "check fetch … " in the order they come after one another, with what is not `succeeded` said. */
inline std::string units(const Json& envelope) {
    std::string out;
    std::vector<Json> rows(envelope["trace"].begin(), envelope["trace"].end());
    std::ranges::sort(rows, {}, [](const Json& row) { return row["unit"].get<std::string>(); });
    for (const Json& row : rows) {
        const std::string status = row["status"];
        out += row["name"].get<std::string>() + (status == "succeeded" ? "" : ":" + status) + (row.contains("error") ? ":" + row["error"]["kind"].get<std::string>() : "") + " ";
    }
    return out;
}
inline Json result_of(const Json& envelope, const std::string& unit) {
    for (const Json& row : envelope["trace"]) {
        if (row["name"] == unit) return row.value("result", Json(nullptr));
    }
    return nullptr;
}

} // namespace excubitor::test
