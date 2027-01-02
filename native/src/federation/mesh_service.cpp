// Domain: federation
#include "federation/mesh_service.hpp"

#include "backend/api_router.hpp"
#include "backend/project_view.hpp"
#include "common/json_fields.hpp"
#include "overview/overview.hpp"
#include "supervisor/launch.hpp"

#include <algorithm>
#include <chrono>

namespace excubitor::federation {
namespace {

using backend::json_response;
using backend::HttpRequest;
using backend::LocalResponse;

constexpr const char* kHealthPath = "/api/v1/federation/health";
constexpr const char* kNodePath = "/api/v1/federation/node";
constexpr std::size_t kBodyBytes = 64 * 1024;

LocalResponse error_response(int status, const std::string& error) { return json_response(Json{{"error", error}}, status); }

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
      payload_deps_{options_.env, options_.database, options_.self,
                    options_.version, options_.alerts, options_.listener},
      auth_({[this] { return monitoring_snapshot(); }, options_.now_ms}) {}

std::size_t MeshService::body_limit(const std::string&) { return kBodyBytes; }

std::size_t MeshService::max_body() { return kBodyBytes; }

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
    if (!options_.monitoring_enabled) return;
    refresh_monitoring();
    constexpr std::chrono::milliseconds kAuthorizationRefresh{250};
    monitoring_task_ = every([this] { refresh_monitoring(); }, [kAuthorizationRefresh] { return kAuthorizationRefresh; },
                             [](const std::string&) {}, kAuthorizationRefresh);
    poll_task_ = every([this] { poll_peers(); }, [this] { return std::chrono::milliseconds(settings().peer_poll_ms); }, [this](const std::string& error) {
        options_.log("excubitor.federation.poller", 40, "peer poll pass failed", Json{{"err", error}});
    }, {});
}

void MeshService::stop() {
    for (auto* task : {&poll_task_, &monitoring_task_, &overview_task_, &payload_task_}) {
        if (*task) (*task)->stop();
    }
}

MeshSettings MeshService::settings() const { return mesh_settings(*options_.catalog->get(), *options_.env); }

std::shared_ptr<const MonitoringSnapshot> MeshService::monitoring_snapshot() const {
    std::lock_guard lock(mutex_);
    return monitoring_ && std::chrono::steady_clock::now() < monitoring_->expires ? monitoring_ : nullptr;
}

void MeshService::refresh_monitoring() {
    if (!options_.monitoring_enabled) return;
    std::lock_guard refresh_lock(monitoring_refresh_mutex_);
    const auto start = std::chrono::steady_clock::now();
    auto next = std::make_shared<MonitoringSnapshot>();
    next->expires = start + std::chrono::seconds(1);
    try {
        next->token = options_.node->mesh_token();
        next->status = describe_mesh_auth(*options_.env, true, !next->token.empty());
        const auto mode = next->status.at("mode");
        next->configured = mode == "legacy-monitor" || mode == "credential_missing" ||
                           mode == "credential_exchange_disabled";
        if (mode == "legacy-monitor") {
            Json ids = Json::array();
            for (const auto& entry : options_.node->monitoring_peers()) {
                auto peer = options_.node->peers().monitoring_credentials(entry);
                if (!peer || peer->token.empty() ||
                    peer->cf_access_id.value_or("").empty() != peer->cf_access_secret.value_or("").empty()) continue;
                next->peers.push_back(std::move(*peer));
            }
            const auto allowed = options_.node->monitoring_peers();
            std::erase_if(next->peers, [&allowed](const RemotePeer& peer) {
                return std::none_of(allowed.begin(), allowed.end(), [&peer](const RemotePeer& entry) {
                    return entry.id == peer.id && entry.base_url == peer.base_url &&
                           entry.created_at == peer.created_at && entry.updated_at == peer.updated_at;
                });
            });
            if (options_.node->mesh_token() != next->token) throw MeshError("monitoring_unavailable");
            ids = Json::array();
            for (const auto& peer : next->peers) ids.push_back(peer.id);
            next->status["legacy_monitor_peers"] = ids;
            next->status["warning"] = ids.empty() ? "利用可能な既存資格を持つ監視対象がありません"
                                                   : std::to_string(ids.size()) + " 拠点を監視できます";
            if (ids.empty()) next->status["mode"] = "no_eligible_peers";
        }
    } catch (const std::exception&) {
        next.reset();
    }
    std::lock_guard lock(mutex_);
    std::set<std::string> unchanged;
    if (monitoring_ && next && monitoring_->token == next->token) {
        for (const auto& peer : next->peers) {
            if (std::any_of(monitoring_->peers.begin(), monitoring_->peers.end(), [&](const auto& old) {
                return old.id == peer.id && old.base_url == peer.base_url && old.created_at == peer.created_at &&
                       old.stored_credentials == peer.stored_credentials;
            })) unchanged.insert(peer.id);
        }
    }
    states_.prune(unchanged);
    monitoring_ = std::move(next);
}

std::vector<RemotePeer> MeshService::monitoring_peers() const {
    const auto snapshot = monitoring_snapshot();
    return snapshot ? snapshot->peers : std::vector<RemotePeer>{};
}

Json MeshService::auth_status() const {
    if (const auto snapshot = monitoring_snapshot()) return snapshot->status;
    return Json{{"mode", options_.monitoring_enabled ? "monitoring_unavailable" : "disabled"},
                {"legacy_monitor_peers", Json::array()}, {"warning", nullptr}, {"reason", nullptr}, {"enabled_at", nullptr}};
}

Json MeshService::with_peer_links(Json local) const {
    const auto peers = peer_states();
    for (const auto& state : peers) local["links"].push_back(state.link());
    local["node_info"]["peers"] = Json{{"registered", peers.size()}, {"enabled", peers.size()}};
    return local;
}

Json MeshService::payload() const {
    std::shared_ptr<const Json> local;
    {
        std::lock_guard lock(mutex_);
        local = payload_;
    }
    return local ? with_peer_links(*local) : Json(nullptr);
}

std::shared_ptr<const monitor::HealthRound> MeshService::capture_local_health(long long& now) {
    std::lock_guard lock(mutex_);
    const auto round = options_.health();
    now = options_.now_ms();
    local_observation_.capture(round, now, monitor::LocalObservation::Clock::now());
    return round;
}

monitor::LocalObservationStatus MeshService::local_observation_status(long long now) const {
    auto status = local_observation_.read(payload_round_, now, monitor::LocalObservation::Clock::now());
    // A view still holding the preceding round cannot report the new round as healthy.
    if (!overview_ || payload_round_ != overview_round_) return {};
    return status;
}

LocalPayloadView MeshService::local_payload_view() const {
    std::shared_ptr<const Json> local;
    monitor::LocalObservationStatus status;
    long long sampled_at = 0;
    {
        std::lock_guard lock(mutex_);
        local = payload_;
        if (local) {
            sampled_at = options_.now_ms();
            status = local_observation_status(sampled_at);
        }
    }
    return {local ? with_peer_links(*local) : Json(nullptr), status, sampled_at};
}

std::vector<PeerState> MeshService::peer_states() const {
    std::vector<PeerIdentity> identities;
    std::lock_guard lock(mutex_);
    if (monitoring_ && std::chrono::steady_clock::now() < monitoring_->expires) {
        for (const auto& peer : monitoring_->peers) identities.push_back({peer.id, peer.name});
    }
    return states_.of(identities);
}

std::shared_ptr<const Json> MeshService::overview() const {
    std::shared_ptr<const Json> local;
    long long now;
    bool stale;
    {
        std::lock_guard lock(mutex_);
        local = overview_;
        if (!local) return {};
        now = options_.now_ms();
        stale = local_observation_status(now).stale;
    }
    Json view = *local;
    if (stale) overview::mark_local_unobserved(view);
    overview::append_peer_sites(view["sites"], peer_states(), now, settings().stale_after_ms);
    return std::make_shared<const Json>(std::move(view));
}

void MeshService::refresh_payload() {
    long long now;
    const auto round = capture_local_health(now);
    auto next = std::make_shared<const Json>(health_payload(payload_deps_, *options_.catalog->get(), now, round));
    auto node = options_.database->with([this](db::Database& database) { return node_snapshot(database, options_.self.node); });
    std::lock_guard lock(mutex_);
    payload_ = std::move(next);
    payload_round_ = round;
    node_payload_ = std::make_shared<const Json>(std::move(node));
}

void MeshService::refresh_overview() {
    const auto catalog = options_.catalog->get();
    overview::OverviewInput input;
    input.node = options_.self.node;
    input.health = capture_local_health(input.now_ms);
    input.peer_stale_after_ms = settings().stale_after_ms;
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
    overview_round_ = input.health;
}

ProbeDeps MeshService::probe_deps() {
    return {
            [this](const RemotePeer& peer, long long timeout_ms) { return options_.node->client().health(peer, std::chrono::milliseconds(timeout_ms)); },
            options_.now_ms,
            [this](const RemotePeer& peer, const PeerOutcome& outcome, bool denied) {
                std::lock_guard refresh_lock(monitoring_refresh_mutex_);
                const auto snapshot = monitoring_snapshot();
                if (!snapshot || std::none_of(snapshot->peers.begin(), snapshot->peers.end(), [&](const auto& entry) {
                    return entry.id == peer.id && entry.base_url == peer.base_url && entry.created_at == peer.created_at &&
                           entry.stored_credentials == peer.stored_credentials;
                })) return false;
                if (denied) {
                    states_.forget(peer.id);
                    return true;
                }
                const auto live = options_.node->monitoring_peers();
                if (std::none_of(live.begin(), live.end(), [&peer](const RemotePeer& entry) {
                        return entry.id == peer.id && entry.base_url == peer.base_url &&
                               entry.created_at == peer.created_at && entry.updated_at == peer.updated_at;
                    }) || !options_.node->peers().mark_monitoring_result(peer, outcome.ok, outcome.error)) {
                    states_.forget(peer.id);
                    return false;
                }
                states_.record(peer, outcome, options_.now_ms());
                return true;
            }};
}

PeerOutcome MeshService::probe(const std::string& id) {
    const auto allowed = monitoring_peers();
    const auto entry = std::find_if(allowed.begin(), allowed.end(), [&id](const RemotePeer& peer) { return peer.id == id; });
    if (entry == allowed.end()) return {.status = "unauthorized", .error = "peer_auth_not_configured"};
    const auto live = options_.node->monitoring_peers();
    const auto live_entry = std::find_if(live.begin(), live.end(), [&](const RemotePeer& peer) {
        return peer.id == id && peer.base_url == entry->base_url && peer.created_at == entry->created_at;
    });
    if (live_entry == live.end()) return {.status = "unauthorized", .error = "peer_auth_not_configured"};
    const auto peer = options_.node->peers().monitoring_credentials(*live_entry);
    if (!peer || peer->stored_credentials != entry->stored_credentials) return {.status = "unauthorized", .error = "peer_auth_not_configured"};
    return probe_peer(probe_deps(), *peer, settings().peer_timeout_ms);
}

void MeshService::poll_peers() {
    constexpr std::size_t kConcurrency = 4;
    const auto peers = monitoring_peers();
    monitor::for_each_limited(peers.size(), kConcurrency, [&](std::size_t i) {
        const PeerOutcome outcome = probe(peers[i].id);
        if (outcome.ok) return;
        options_.log("excubitor.federation.poller", 20, "peer health poll failed",
                     Json{{"peer", peers[i].name}, {"status", outcome.status}, {"error", fields::or_null(outcome.error)}});
    });
}

std::optional<LocalResponse> MeshService::peer_route(const HttpRequest& request) {
    const bool reading = request.method == "GET" || request.method == "HEAD";
    const bool health = reading && request.path == kHealthPath;
    const bool node = reading && request.path == kNodePath;
    if (!health && !node) return std::nullopt;
    if (!options_.monitoring_enabled) return error_response(403, "monitoring_disabled");
    const auto result = auth_.authenticate(request, request.https, body_limit(request.path));
    if (const auto* refusal = std::get_if<Refusal>(&result)) return error_response(refusal->status, refusal->error);
    const Caller& caller = std::get<Caller>(result);
    if (!caller.may_monitor(options_.now_ms())) return error_response(403, "forbidden");
    std::shared_ptr<const Json> current;
    {
        std::lock_guard lock(mutex_);
        current = node ? node_payload_ : payload_;
    }
    if (!current) return error_response(503, "snapshot_pending");
    return json_response(node ? *current : with_peer_links(*current));
}

} // namespace excubitor::federation
