#include "federation/mesh_service.hpp"

#include "backend/api_router.hpp"
#include "backend/project_view.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "overview/overview.hpp"
#include "revisor_build/executor.hpp"
#include "supervisor/launch.hpp"

#include <algorithm>
#include <chrono>

namespace excubitor::federation {
namespace {

using backend::json_response;
using backend::LocalRequest;
using backend::LocalResponse;

constexpr const char* kHealthPath = "/api/v1/federation/health";
constexpr const char* kNodePath = "/api/v1/federation/node";
constexpr const char* kVaultPath = "/api/v1/federation/vault/env";
constexpr const char* kOperationsPath = "/api/v1/federation/operations";
constexpr const char* kReauthorizePath = "/api/v1/federation/operations/reauthorize";
constexpr const char* kBuildPath = "/api/v1/federation/operations/revisor-build";
constexpr const char* kBundlePath = "/api/v1/federation/git/bundle";
constexpr const char* kColabPath = "/api/v1/federation/colab/jobs";

constexpr std::size_t kBodyBytes = 64 * 1024;
/** MAX_BUILD_BODY_BYTES: 64 MiB as base64 and what is around it. */
constexpr std::size_t kBuildBodyBytes = (64u * 1024 * 1024 + 2) / 3 * 4 + 1024 * 1024;

LocalResponse error_response(int status, const std::string& error) { return json_response(Json{{"error", error}}, status); }

/** Routes for peers that the Node backend still answers. */
bool node_answers(const LocalRequest& request) {
    return request.path.starts_with(kColabPath) && (request.method == "POST" || request.method == "GET" || request.method == "HEAD");
}

/** Routes of backend/operation_routes. */
bool is_operation_route(const LocalRequest& request) {
    const std::string& path = request.path;
    if (request.method == "POST") return path == kOperationsPath || path == kReauthorizePath || path == kBuildPath;
    if (request.method != "GET" && request.method != "HEAD") return false;
    return path.starts_with(std::string(kOperationsPath) + "/") || path == kBundlePath;
}

std::unique_ptr<monitor::PeriodicTask> every(std::function<void()> run, std::function<std::chrono::milliseconds()> interval,
                                             std::function<void(const std::string&)> on_error, std::chrono::milliseconds delay) {
    monitor::PeriodicOptions options;
    options.run = std::move(run);
    options.interval = std::move(interval);
    options.on_error = std::move(on_error);
    options.initial_delay = delay;
    auto task = std::make_unique<monitor::PeriodicTask>(std::move(options));
    task->start();
    return task;
}

} // namespace

MeshService::MeshService(MeshServiceOptions options)
    : options_(std::move(options)),
      payload_deps_{options_.env,    options_.database, &options_.node->peers(), &states_, options_.self,
                    options_.version, options_.health,   options_.alerts,         options_.listener},
      auth_({options_.env, &options_.node->peers(), &options_.node->client(), options_.database, [this] { return options_.node->mesh_token(); },
             options_.now_ms}) {}

std::size_t MeshService::body_limit(const std::string& path) {
    constexpr std::size_t kSmall = 4 * 1024;
    // Only a Mac builds for others: elsewhere nobody's build is read just to be refused.
    if (path == kBuildPath && revisor_build::runs_on_mac()) return kBuildBodyBytes;
    return path == kReauthorizePath || path.starts_with(kColabPath) ? kSmall : kBodyBytes;
}

std::size_t MeshService::max_body() { return kBuildBodyBytes; }

void MeshService::start() {
    constexpr std::chrono::milliseconds kRefresh{10'000};
    const auto refresh_every = [kRefresh] { return kRefresh; };
    // Before a peer can ask: the first request must not race a timer.
    try {
        refresh_payload();
    } catch (const std::exception&) {
        options_.log("excubitor.federation.cache", 40, "initial federation snapshot unavailable", Json::object());
    }
    payload_task_ = every([this] { refresh_payload(); }, refresh_every, [this](const std::string&) {
        options_.log("excubitor.federation.cache", 40, "federation snapshot refresh failed; retaining last snapshot", Json::object());
    }, kRefresh);
    overview_task_ = every([this] { refresh_overview(); }, refresh_every, [this](const std::string&) {
        options_.log("excubitor.overview", 40, "overview refresh failed; retaining last snapshot", Json::object());
    }, {});
    poll_task_ = every([this] { poll_peers(); }, [this] { return std::chrono::milliseconds(settings().peer_poll_ms); }, [this](const std::string& error) {
        options_.log("excubitor.federation.poller", 40, "peer poll pass failed", Json{{"err", error}});
    }, {});
}

void MeshService::stop() {
    for (auto* task : {&poll_task_, &overview_task_, &payload_task_}) {
        if (*task) (*task)->stop();
    }
}

MeshSettings MeshService::settings() const { return mesh_settings(*options_.catalog->get(), *options_.env); }

Json MeshService::payload() const { return health_payload(payload_deps_, *options_.catalog->get(), options_.now_ms()); }

std::vector<PeerState> MeshService::peer_states() const { return states_.of(options_.node->peers().enabled()); }

std::shared_ptr<const Json> MeshService::overview() const {
    std::lock_guard lock(mutex_);
    return overview_;
}

void MeshService::refresh_payload() {
    // Also what a request is authenticated against, so that this reads no database then.
    (void)options_.node->peers().list();
    auto next = std::make_shared<const std::string>(lapilli::json::stringify(payload()));
    std::lock_guard lock(mutex_);
    payload_ = std::move(next);
}

void MeshService::refresh_overview() {
    const auto catalog = options_.catalog->get();
    overview::OverviewInput input;
    input.node = options_.self.node;
    input.health = options_.health();
    input.peers = peer_states();
    input.peer_stale_after_ms = settings().stale_after_ms;
    input.now_ms = options_.now_ms();
    input.projects = options_.database->with([&](db::Database& database) {
        const auto profile = supervisor::read_launch_profile(database);
        input.profile_configured = profile.configured;
        if (profile.auto_launch) input.startup.insert(profile.selection.begin(), profile.selection.end());
        backend::PlanInput plan{backend::read_states(database), {profile.selection.begin(), profile.selection.end()}, std::nullopt, {}};
        return backend::project_view(backend::plan_projects(fields::list(*catalog, "services"), plan), database, {});
    });
    auto next = std::make_shared<const Json>(overview::collect_overview(input));
    std::lock_guard lock(mutex_);
    overview_ = std::move(next);
}

ProbeDeps MeshService::probe_deps() {
    return {&options_.node->peers(), &states_,
            [this](const RemotePeer& peer, long long timeout_ms) { return options_.node->client().health(peer, std::chrono::milliseconds(timeout_ms)); },
            options_.now_ms};
}

PeerOutcome MeshService::probe(const RemotePeer& peer) { return probe_peer(probe_deps(), peer, settings().peer_timeout_ms); }

void MeshService::poll_peers() {
    constexpr std::size_t kConcurrency = 4;
    const MeshSettings current = settings();
    auto peers = options_.node->peers().list();
    std::erase_if(peers, [](const RemotePeer& peer) { return !peer.enabled; });
    std::set<std::string> ids;
    for (const auto& peer : peers) ids.insert(peer.id);
    states_.prune(ids);
    const ProbeDeps deps = probe_deps();
    monitor::for_each_limited(peers.size(), kConcurrency, [&](std::size_t i) {
        const PeerOutcome outcome = probe_peer(deps, peers[i], current.peer_timeout_ms);
        if (outcome.ok) return;
        options_.log("excubitor.federation.poller", 20, "peer health poll failed",
                     Json{{"peer", peers[i].name}, {"status", outcome.status}, {"error", fields::or_null(outcome.error)}});
    });
    tell_alerts(current);
}

void MeshService::tell_alerts(const MeshSettings& settings) {
    const auto discord = options_.discord();
    // The node's own encrypted settings decide; the variable is for a node whose settings nobody can change.
    if (!settings.alert_notify && !(discord && discord->peer_alerts)) return;
    if (!discord || !discord->enabled) return;
    std::vector<AlertObservation> seen{{"self", options_.self.node, "up", std::nullopt, options_.alerts()}};
    for (const auto& state : peer_states()) {
        const Json* alerts = state.status == "up" && state.payload ? fields::member(*state.payload, "alerts") : nullptr;
        seen.push_back({state.peer_id, state.node(), state.status, state.error, alerts == nullptr ? Json(nullptr) : *alerts});
    }
    try {
        notifier_.notify(seen, options_.now_ms(), settings.peer_down_after_ms,
                         [&](const std::string& text) { options_.send(discord->webhook_url, text); });
    } catch (const std::exception& error) {
        options_.log("excubitor.federation.alerts", 40, "federation alert notification failed; retrying next pass", Json{{"err", error.what()}});
    }
}

LocalResponse MeshService::deliver_vault(const Caller& caller, const LocalRequest& request) const {
    const char* logger = "excubitor.vault.federation";
    const auto given = lapilli::json::try_parse(request.body);
    const Json document = given.value_or(Json(nullptr));
    fields::BodyReader body(document);
    const auto service = body.text("service", {.min = 1, .max = 128});
    if (!body.ok()) return error_response(400, "invalid_body");
    if (caller.vault_keys(*service, options_.now_ms()).empty()) {
        options_.log(logger, 40, "vault grant denied", Json{{"peer", caller.peer_name}, {"service", *service}});
        return error_response(403, "vault_grant_required");
    }
    const auto values = options_.vault->with([&service](vault::Vault& vault) { return vault.env_for(*service); });
    if (!values) return error_response(404, "not_bound");
    // Opening the values took time: is the grant still good?
    const auto allowed = caller.vault_keys(*service, options_.now_ms());
    if (allowed.empty()) return error_response(403, "vault_grant_expired");
    const auto granted = [&allowed](const std::string& name) { return std::find(allowed.begin(), allowed.end(), name) != allowed.end(); };
    Json env = Json::object();
    Json visibility = Json::object();
    Json names = Json::array();
    Json missing = Json::array();
    for (const auto& [name, value] : values->env.items()) {
        if (!granted(name)) continue;
        env[name] = value;
        const auto known = values->visibility.find(name);
        visibility[name] = known == values->visibility.end() ? Json("secret") : *known;
        names.push_back(name);
    }
    for (const auto& name : values->missing) {
        if (granted(name)) missing.push_back(name);
    }
    options_.log(logger, 30, "vault values delivered to peer",
                 Json{{"peer", caller.peer_name}, {"service", *service}, {"names", names}, {"missing", missing}});
    return json_response(Json{{"env", env}, {"missing", missing}, {"visibility", visibility}});
}

std::optional<LocalResponse> MeshService::peer_route(const LocalRequest& request) {
    const bool reading = request.method == "GET" || request.method == "HEAD";
    const bool health = reading && request.path == kHealthPath;
    const bool node = reading && request.path == kNodePath;
    const bool vault = request.method == "POST" && request.path == kVaultPath;
    const bool relayed = !health && !node && !vault && node_answers(request);
    const bool operation = options_.operations && is_operation_route(request);
    if (!health && !node && !vault && !relayed && !operation) return std::nullopt;
    const auto result = auth_.authenticate(request, request.https, body_limit(request.path));
    if (const auto* refusal = std::get_if<Refusal>(&result)) return error_response(refusal->status, refusal->error);
    const Caller& caller = std::get<Caller>(result);
    if (relayed) {
        LocalResponse onward;
        // The peer named this node's mesh address, which the browser guard in Node does not know.
        onward.relay_with = backend::HeaderList{{"Host", "127.0.0.1"},
                                                {"x-excubitor-native-token", options_.native_token},
                                                {"x-excubitor-native-caller", caller_header(caller)}};
        return onward;
    }
    if (operation) return options_.operations(caller, request).value_or(error_response(404, "not_found"));
    if (vault) return deliver_vault(caller, request);
    if (!caller.may_monitor(options_.now_ms())) return error_response(403, "forbidden");
    if (node) {
        return json_response(options_.database->with([this](db::Database& database) { return node_snapshot(database, options_.self.node); }));
    }
    std::shared_ptr<const std::string> current;
    {
        std::lock_guard lock(mutex_);
        current = payload_;
    }
    if (!current) return error_response(503, "snapshot_pending");
    LocalResponse response;
    response.body = *current;
    return response;
}

} // namespace excubitor::federation
