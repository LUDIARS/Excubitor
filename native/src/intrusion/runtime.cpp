// Domain: intrusion
#include "intrusion/runtime.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "daily/daily_scheduler.hpp"
#include "intrusion/messages.hpp"
#include "intrusion/monitor.hpp"
#include "intrusion/origins.hpp"
#include "intrusion/request_filter.hpp"
#include "intrusion/tunnel_rules.hpp"
#include "security_defense/inventory.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace excubitor::intrusion {
namespace {

using namespace std::chrono_literals;

constexpr const char* kLogger = "excubitor.intrusion";
constexpr const char* kWebhook = "EXCUBITOR_SECURITY_DISCORD_WEBHOOK";

int public_port(const Json& catalog) {
    for (const Json& service : fields::list(catalog, "services")) {
        if (fields::text_or_empty(service, "code") != "excubitor") continue;
        for (const Json& entry : fields::list(service, "ports")) {
            if (fields::text_or_empty(entry, "role") == "public-ingress") return static_cast<int>(fields::number(entry, "port").value_or(0));
        }
    }
    return 0;
}

bool contains(const std::vector<std::string>& list, const std::string& item) { return std::find(list.begin(), list.end(), item) != list.end(); }

} // namespace

Runtime::Runtime(RuntimeOptions options) : options_(std::move(options)), config_(read_config(*options_.env, options_.root)) {}

Runtime::~Runtime() { stop(); }

bool Runtime::started() const {
    std::lock_guard lock(mutex_);
    return started_;
}

TunnelControl Runtime::tunnels(std::chrono::milliseconds time) const {
    const auto deadline = std::chrono::steady_clock::now() + time;
    const auto fetch = [this, deadline](const lapilli::http::ClientRequest& asked) {
        lapilli::http::ClientRequest request = asked;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left <= 0ms) throw std::runtime_error("Cloudflare did not answer in time");
        request.timeout = std::min(request.timeout, left);
        request.cancel = &cancel_;
        return options_.fetch(request);
    };
    const cf_tunnel::Cloudflare api(credentials_, fetch);
    TunnelControl out;
    out.read = [api](const std::string& tunnel) { return api.tunnel_config(tunnel); };
    out.write = [api](const std::string& tunnel, const Json& config) { (void)api.put_tunnel_config(tunnel, config); };
    return out;
}

void Runtime::start() {
    if (!config_) return;
    try {
        start_parts();
    } catch (...) {
        stop();
        throw;
    }
    std::lock_guard lock(mutex_);
    started_ = ran_ = true;
}

void Runtime::start_parts() {
    const Json catalog = options_.catalog();
    port_ = public_port(catalog);
    if (port_ == 0) throw std::runtime_error("public-ingress port is missing from Excubitor catalog");
    management_ = validate_origin_targets(catalog, *config_, port_);
    const auto allowed = options_.allowed_hosts();
    for (const Route& route : config_->routes) {
        if (!contains(allowed, route.hostname)) throw std::runtime_error("intrusion hostname outside CF allowlist");
    }
    credentials_ = cf_tunnel::resolve_credentials(*options_.env, options_.vault_values);
    const std::string webhook = daily::normalize_discord_webhook_url(fields::text_or_empty(options_.vault_values({kWebhook}), kWebhook));
    const auto file = [this](const char* name) { return node_path::resolve(options_.root, name); };
    verify_existing_origins(tunnels(30s), *config_, port_, OriginApprovals(file("data/intrusion-origin-approvals.json")), management_);
    store_ = std::make_unique<IntrusionStore>(file("data/intrusion.sqlite"));
    const bool unclean = store_->was_running();
    evidence_ = std::make_unique<EvidenceLog>(options_.logs_root);

    security_defense::DefenseOptions defense;
    defense.config = security_defense::read_config(*options_.env, options_.root);
    std::vector<std::string> services;
    for (const Route& route : config_->routes) services.push_back(route.service);
    security_defense::add_services(defense.config, services);
    defense.site = config_->site;
    defense.database_path = file("data/security-defense.sqlite");
    defense.sources.files = [this, catalog, watched = defense.config.watch_paths] {
        return security_defense::file_inventory(catalog, watched, options_.root, *options_.env);
    };
    defense.sources.host = [run = security_defense::real_collector(*options_.env, options_.root, cancel_)](long long since) {
        return security_defense::observe_host(since, run);
    };
    defense.sources.processes = options_.processes;
    defense.sources.network = options_.network;
    defense.send = [this, webhook](const std::string& message) { options_.send(webhook, message); };
    defense.now_ms = options_.now_ms;
    defense.log = [this](int level, const std::string& message, const Json& fields) { options_.log("excubitor.security-defense", level, message, fields); };
    defense_ = std::make_unique<security_defense::Defense>(std::move(defense));
    defense_->start();

    visits_ = std::make_unique<UserAccessLog>(write_under(options_.logs_root),
                                              [this](const std::string& message) { options_.log(kLogger, 40, message, Json::object()); });
    guard_ = make_guard(webhook, unclean);
    GatewayOptions gateway;
    gateway.config = *config_;
    gateway.port = port_;
    gateway.guard = guard_.get();
    gateway.now_ms = options_.now_ms;
    gateway.new_id = options_.new_id;
    gateway.on_access = [this](const Access& access, const Visitor& visitor) { visits_->record(access, visitor); };
    gateway.on_failure = [this](const std::string& message) { options_.log(kLogger, 50, message, Json::object()); };
    gateway_ = std::make_unique<Gateway>(std::move(gateway));
    gateway_->start();
    guard_->start();
}

std::unique_ptr<Guard> Runtime::make_guard(const std::string& webhook, bool unclean) {
    const auto warn = [this](const std::string& message) { options_.log(kLogger, 40, message, Json::object()); };
    const auto record = [this](const Access& access, int status, const Decision& decision) {
        try {
            evidence_->write(access, status, decision);
        } catch (const std::exception&) {
            defense_->record_failed();
            throw;
        }
        defense_->count(access, status, decision);
    };
    if (config_->request_filter) {
        RequestFilterDeps deps;
        deps.record = record;
        deps.policy = &defense_->policy();
        deps.notify = [this, webhook](const Access& access, const std::string& reason) { options_.send(webhook, denial_message(config_->site, access, reason)); };
        deps.warn = warn;
        deps.now_ms = options_.now_ms;
        store_->mark_running(true);
        if (unclean) warn("unclean restart recorded; request filtering remains active without site cutoff");
        return std::make_unique<RequestFilter>(*config_, std::move(deps));
    }
    MonitorDeps deps;
    deps.load = [this] { return store_->read(); };
    deps.save = [this](const Incident& incident) { store_->save(incident); };
    deps.record = record;
    deps.contain = [this] {
        contain_tunnels(tunnels(15s), *config_, options_.allowed_hosts(), [this](const std::string& id, const Json& before) { store_->save_tunnel(id, before); });
    };
    deps.notify = [this, webhook](const Incident& incident) { options_.send(webhook, incident_message(incident)); };
    deps.close_connections = [this] {
        if (gateway_) gateway_->close_connections();
    };
    deps.warn = warn;
    deps.now_ms = options_.now_ms;
    deps.new_id = options_.new_id;
    auto cutoff = std::make_unique<SiteCutoff>(*config_, std::move(deps));
    store_->mark_running(true);
    // Nobody knows what happened while nothing watched.
    if (unclean) cutoff->trip("excubitor", options_.now_ms(), "unclean_restart");
    return cutoff;
}

void Runtime::stop() {
    {
        std::lock_guard lock(mutex_);
        started_ = false;
    }
    if (gateway_) gateway_->stop();
    // Cloudflare and the collectors are not waited for. What is left is in the store and goes on at the next start.
    cancel_ = true;
    if (guard_) guard_->stop();
    if (defense_) defense_->stop();
    if (!std::exchange(ran_, false) || guard_->blocked()) return;
    try {
        store_->mark_running(false);
    } catch (const std::exception& error) {
        options_.log(kLogger, 40, "the end could not be recorded", Json{{"err", error.what()}});
    }
}

Json Runtime::status() {
    if (!config_) return lapilli::json::parse(R"({"state":"unconfigured","coverage":"unverified"})");
    if (!started()) return lapilli::json::parse(R"({"state":"starting","coverage":"unverified"})");
    Json out = guard_->status();
    out["site"] = config_->site;
    out["enforcement"] = config_->request_filter ? "request-filter" : "site-cutoff";
    out["userAccessLogging"] = visits_->status();
    if (config_->request_filter) {
        const auto incident = store_->read();
        out["previousIncident"] = incident ? incident->to_json() : Json(nullptr);
    }
    out["coverage"] = "unverified";
    out["configuredHostnames"] = Json::array();
    for (const Route& route : config_->routes) out["configuredHostnames"].push_back(route.hostname);
    return out;
}

Json Runtime::verify() {
    const TunnelControl api = tunnels(30s);
    verify_existing_origins(api, *config_, port_, OriginApprovals(node_path::resolve(options_.root, "data/intrusion-origin-approvals.json")), management_, false);
    return verify_coverage(api, *config_, port_);
}

security_defense::Defense* Runtime::defense() { return started() ? defense_.get() : nullptr; }

void Runtime::check_route(const std::string& hostname, const std::string& service) {
    if (!config_) return;
    const std::string host = lapilli::text::ascii_lower(lapilli::text::js_trim(hostname));
    if (std::none_of(config_->routes.begin(), config_->routes.end(), [&host](const Route& route) { return route.hostname == host; })) return;
    if (!started()) throw std::runtime_error("intrusion gateway is not running; public routes cannot change now");
    if (guard_->blocked()) throw std::runtime_error("intrusion latch blocks public route changes; use the maintenance recovery procedure");
    const std::string target = service.ends_with('/') ? service.substr(0, service.size() - 1) : service;
    if (target != "http://127.0.0.1:" + std::to_string(port_)) throw std::runtime_error("protected hostname must route through the intrusion gateway");
}

} // namespace excubitor::intrusion
