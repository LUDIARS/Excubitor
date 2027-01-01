// Domain: http-api
#include "backend/site_operations_part.hpp"

#include "backend/operation_routes.hpp"
#include "backend/update_routes.hpp"
#include "bootstrap/bootstrap.hpp"
#include "catalog/root_catalog.hpp"
#include "catalog/roots.hpp"
#include "chain/held_files.hpp"
#include "chain/own_contract.hpp"
#include "local_control/client.hpp"
#include "operations/execute.hpp"
#include "operations/mesh_source.hpp"
#include "operations/operation_chains.hpp"
#include "operations/peer_operations.hpp"
#include "operations/runner.hpp"
#include "operations/self_recovery.hpp"
#include "operations/site_client.hpp"
#include "operations/site_operations.hpp"
#include "operations/supervisor_restart.hpp"
#include "process/exec_capture.hpp"
#include "process/identity.hpp"
#include "revisor_build/executor.hpp"
#include "secrets/master_key.hpp"
#include "secrets/service_agent_token.hpp"

#include <lapilli/http/client.hpp>

#include <atomic>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace excubitor::backend {

namespace fed = federation;
namespace ops = operations;
using lapilli::Json;

namespace {

long long own_pid() {
#ifdef _WIN32
    return static_cast<long long>(::GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

/** Without a shell, as every command of an operation. */
process::ExecCapture run_command() {
    return [](const std::string& command, const std::vector<std::string>& arguments, const std::string& cwd, std::chrono::milliseconds timeout, bool shell) {
        return process::exec_capture(command, arguments, cwd, timeout, shell);
    };
}

celeritas::PeerAddress address_of(const fed::PeerLink& peer) { return {.service = peer.service, .url = peer.url, .local = false}; }

/** The scripts of a service's own first set-up are for Node.js, which that service needs anyway. */
constexpr const char* kNode = "node";

} // namespace

/** In the order they depend on each other. */
struct SiteOperationsPart::Impl {
    SiteOperationsPartDeps deps;
    const env::Reader& env = *deps.env;
    const std::string ars_root = catalog::ars_root(env, deps.root);
    const std::function<std::string()> new_id = [] { return local_control::random_uuid(); };
    const process::ExecCapture exec = run_command();
    const update::Checkouts checkouts{env.get("EXCUBITOR_ARS_ROOT")};
    const update::UpdateSteps steps{checkouts, {}};
    Updates updates{{deps.catalog, &checkouts, chain::now_ms, positive_env(env, "EXCUBITOR_UPDATE_CACHE_MS", 300000), logger("excubitor.update")}};
    db::SharedDatabase database{deps.db_path};
    ops::OperationStore store{database};
    update::WorkSlots slots;
    const update::ApplyDeps apply{&database, &steps, deps.control, new_id, &slots};
    ops::Permits permits;
    ops::Approvals approvals;
    ops::SiteTokens site_tokens;
    std::atomic<bool> over{false};
    chain::HeldFiles held_files{chain::now_ms};
    const ops::SiteClient site_client{{&env, &deps.mesh_node->client(), &held_files,
                                       [this](const fed::PeerLink& peer, std::uint16_t operation, const portus::Json& params, std::chrono::milliseconds wait) {
                                           return ask_site(peer, operation, params, wait);
                                       },
                                       [this](const fed::PeerLink& peer) { return deps.entrance->node().chains_at(address_of(peer)); },
                                       [this](const std::string& service) { return deps.entrance->node().credential(service); }, [this] { return !over; }}};
    const ops::ReauthorizeDeps reauthorize = reauthorize_deps();
    const ops::ExecuteDeps execute = execute_deps();
    const ops::RecoveryDeps recovery = recovery_deps();
    /** Before the runner: it is followed until the last request ended. */
    std::unique_ptr<ops::OperationChains> chains;
    ops::OperationRunner runner{runner_deps()};
    ops::PeerOperations peer_operations{{deps.entrance ? &deps.entrance->chains() : nullptr, &env, &deps.mesh_node->client(), &approvals,
                                         [this](const fed::PeerLink& peer) { return deps.entrance->node().chains_at(address_of(peer)); },
                                         [this](const std::string& service) { return deps.entrance->node().credential(service); }, chain::now_ms}};
    OperationRoutesDeps routes = route_deps();

    explicit Impl(SiteOperationsPartDeps given) : deps(std::move(given)) {
        slots.on_freed([this] { runner.wake(); });
        ops::OperationChainsDeps chained;
        chained.chains = &deps.entrance->chains();
        chained.lifecycle = &deps.entrance->lifecycle();
        chained.accept = routes.accept;
        chained.slots = &slots;
        chained.occupies = [this](const ops::Record& operation) { return occupies(operation); };
        chained.log = logger("excubitor.federation.operations");
        chains = std::make_unique<ops::OperationChains>(std::move(chained));
        routes.operation_chains = chains.get();
    }

    [[nodiscard]] std::function<void(int, const std::string&, const Json&)> logger(const char* name) const {
        return [log = deps.log, name](int level, const std::string& message, const Json& fields) { log(name, level, message, fields); };
    }

    [[nodiscard]] update::Occupancy occupies(const ops::Record& operation) const { return ops::occupancy_of(operation, *deps.catalog->get(), ars_root); }

    /** Another site, over the connection between services: only at the address the administrator's file gives. */
    [[nodiscard]] celeritas::Answer ask_site(const fed::PeerLink& peer, std::uint16_t operation, const portus::Json& params, std::chrono::milliseconds wait) const {
        return deps.entrance->node().call(address_of(peer), operation, chain::kOwnContractVersion, params, wait);
    }

    ops::ReauthorizeDeps reauthorize_deps() {
        const auto is_key_of = [this](const std::string& service, const std::string& key) { return deps.entrance->node().is_key_of(service, key); };
        return {&env, &deps.mesh_node->peers(), &deps.mesh_node->client(), &deps.mesh->auth(), chain::now_ms, [this, is_key_of](const fed::PeerLink& peer, const ops::ApprovedScope& approved) {
                    const auto call = [&](const portus::Json& params, std::chrono::milliseconds wait) { return ask_site(peer, chain::kSiteGrantRenew, params, wait); };
                    return ops::renew_over_link(peer, approved, deps.mesh->auth(), is_key_of, call, chain::now_ms);
                }};
    }

    ops::ExecuteDeps execute_deps() {
        ops::ExecuteDeps out;
        out.catalog = [this] { return deps.catalog->get(); };
        out.database = &database;
        out.store = &store;
        out.steps = &steps;
        out.slots = &slots;
        out.apply = apply;
        out.control = deps.control;
        out.exec = exec;
        out.root = deps.root;
        out.workspace_root = checkouts.workspace_root();
        out.boot_hash = deps.boot_hash;
        out.mesh.download = [this](const fed::RemotePeer& peer, const std::string& repository, const std::string& destination) {
            auto linked = site_client.bundle(peer, repository, destination);
            return linked ? std::move(*linked) : deps.mesh_node->client().bundle(peer, repository, destination);
        };
        out.mesh.approve = [this](const std::string& repository, const std::string& file) { ops::require_approved_bundle(env, repository, file); };
        out.mesh.exec = exec;
        out.mesh.steps = &steps;
        out.concordia = {&env, &deps.mesh_node->client(), &site_tokens, chain::now_ms, [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); }};
        out.bootstrap.env = &env;
        out.bootstrap.root = deps.root;
        out.bootstrap.ars_root = ars_root;
        out.bootstrap.load_catalog = [this] { return catalog::load_root_catalog(env, deps.root).catalog; };
        out.bootstrap.control = deps.control;
        out.bootstrap.exec = exec;
        out.bootstrap.mesh = out.mesh;
        out.bootstrap.run_script = [](const std::string& script, const std::vector<std::string>& arguments, const std::string& cwd,
                                      const std::vector<std::pair<std::string, std::string>>& variables) { return bootstrap::run_node_script(kNode, script, arguments, cwd, variables); };
        out.bootstrap.service_token = [this](const std::string& code) { return secrets::service_agent_token(code, secrets::MasterKeys(env).current()); };
        revisor_build::ExecutorDeps build;
        build.env = &env;
        build.now_ms = chain::now_ms;
        build.log = logger("excubitor.revisor-build");
        out.build = [build](const ops::Job& job, const Json&) { return revisor_build::execute_build(job, build); };
        return out;
    }

    ops::RecoveryDeps recovery_deps() {
        ops::RecoveryDeps out;
        out.catalog = execute.catalog;
        out.store = &store;
        out.control = deps.control;
        out.root = deps.root;
        out.own_pid = own_pid();
        out.plan = [](const auto& generation) { return ops::plan_supervisor_restart(generation, ops::real_restart_context()); };
        out.restart = [](const ops::RestartCommand& command) { (void)ops::real_restart_context().run(command.command, command.args); };
        return out;
    }

    ops::RunnerDeps runner_deps() {
        ops::RunnerDeps out;
        out.database = &database;
        out.store = &store;
        out.permits = &permits;
        out.site_tokens = &site_tokens;
        out.execute = [this](const ops::Job& job) { return ops::execute(job, execute); };
        out.recover_self = [this](ops::Record& operation, const std::string& expected, const std::atomic<bool>& stopping, update::Progress& progress) {
            ops::recover_self(operation, expected, stopping, recovery, progress);
        };
        out.find_peer = [this](const std::string& id) { return deps.mesh_node->peers().get(id); };
        out.reauthorize = [this](const ops::Record& operation) { return ops::reauthorize_queued(operation, reauthorize); };
        out.now_ms = chain::now_ms;
        out.log = logger("excubitor.federation.operations");
        out.slots = &slots;
        out.occupies = [this](const ops::Record& operation) { return occupies(operation); };
        out.resumed = [this](const ops::Record& operation, const std::atomic<bool>& stopping) { return chains->resumed(operation, stopping); };
        out.follower = [this](const std::string& id) { return chains->follower(id); };
        return out;
    }

    OperationRoutesDeps route_deps() {
        OperationRoutesDeps out;
        out.env = &env;
        out.catalog = deps.catalog;
        out.store = &store;
        out.accept = {&env, &database, &store, &runner, &permits, &site_tokens, {&steps, exec, deps.root}, new_id, chain::now_ms};
        out.reauthorize = reauthorize;
        out.approvals = &approvals;
        out.builds = {&deps.mesh_node->peers(),
                      [this](const fed::RemotePeer& peer, const fed::MeshClient::Call& call) {
                          auto ends = call;
                          ends.cancel = &over;
                          return deps.mesh_node->client().call(peer, ends);
                      },
                      &approvals, chain::now_ms,
                      [this](const std::string& revisor, const std::string& exchange, const std::string& directory) {
                          return revisor_build::ingest_with_revisor(kNode, revisor, exchange, directory, &over);
                      },
                      [this](const fed::RemotePeer& peer, const std::string& id, const std::string& body) { return site_client.request_build(peer, id, body); },
                      [this](const fed::RemotePeer& peer, const std::string& id) { return site_client.read_build(peer, id); }};
        out.exec = exec;
        out.now_ms = chain::now_ms;
        out.is_mac = revisor_build::runs_on_mac();
        out.arch = revisor_build::machine_arch();
        out.chains = deps.screens;
        out.peer_operations = &peer_operations;
        return out;
    }
};

SiteOperationsPart::SiteOperationsPart(SiteOperationsPartDeps deps) : impl_(std::make_unique<Impl>(std::move(deps))) {}

SiteOperationsPart::~SiteOperationsPart() = default;

std::vector<portus::ChainOperation> SiteOperationsPart::chain_operations() {
    auto out = ops::operation_chain_declarations();
    out.push_back(ops::peer_operation_declaration());
    return out;
}

bool SiteOperationsPart::goes_on(db::SharedDatabase& database, const portus::ChainRecord& chain) {
    ops::OperationStore asked_before(database);
    return ops::OperationChains::goes_on(chain, asked_before);
}

void SiteOperationsPart::add_routes(ApiRouter& router) {
    Impl& own = *impl_;
    add_update_routes(router, own.updates, {own.deps.catalog, &own.checkouts, &own.database, own.apply, own.deps.screens, own.chains.get(), own.routes.accept});
    add_operation_routes(router, own.routes);
}

std::optional<LocalResponse> SiteOperationsPart::answer_peer(const fed::Caller& caller, const HttpRequest& request) {
    return answer_peer_operation(impl_->routes, caller, request);
}

void SiteOperationsPart::start() {
    impl_->updates.start();
    impl_->runner.start(impl_->deps.boot_hash);
}

bool SiteOperationsPart::stop(std::chrono::milliseconds grace) {
    impl_->over = true;
    const bool ended = impl_->runner.stop(grace);
    impl_->peer_operations.stop();
    impl_->updates.stop();
    return ended;
}

} // namespace excubitor::backend
