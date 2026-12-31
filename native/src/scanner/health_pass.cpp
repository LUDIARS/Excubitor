// Domain: scanner
#include "scanner/health_pass.hpp"
#include "common/env.hpp"
#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include <lapilli/text.hpp>
#include <algorithm>
#include <set>
#include <thread>

namespace excubitor::scanner {

Result http_result(int status, std::string_view content_type, std::string_view body) {
    const bool ok = status >= 200 && status < 300;
    Result result{ok, ok ? "http" : "failed", "HTTP " + std::to_string(status)};
    if (!ok || body.size() > 16384 || env::locale_lower_en_us(content_type).find("json") == std::string::npos)
        return result;
    const auto parsed = lapilli::json::try_parse(body);
    if (parsed && parsed->is_object() && parsed->contains("version")) {
        auto version = process::normalized_version_component(parsed->at("version"));
        if (version && lapilli::text::to_utf16(*version).size() <= 64) result.reported_version = version;
    }
    return result;
}

std::string reconcile_status(const Text& disk, const Text& reported) {
    const auto a = lapilli::text::js_trim(disk.value_or(""));
    const auto b = lapilli::text::js_trim(reported.value_or(""));
    const auto unknown = [](const std::string& v) { return v.empty() || v == "unknown" || v == "0.0.0+unversioned"; };
    if (unknown(a) || unknown(b)) return "unknown";
    return a == b ? "match" : "mismatch";
}

namespace {

struct Inputs {
    std::set<int> ports, outside_tailscale;
    std::map<int, std::vector<long long>> holders;
    std::set<std::string> images;
    bool ports_available = false;
    bool ports_requested = false;
};

std::string probe_type(const Json& service) {
    const auto h = service.find("health");
    return h != service.end() && h->is_object() ? h->value("type", "") : "";
}

bool native_port(const Json& service) {
    return service.value("runtime", "") == "native" && !process::managed_ports_for_service(service).empty();
}

void load_ports(Inputs& inputs, const Sources& sources) {
    if (!sources.listeners) throw std::invalid_argument("listener source missing");
    inputs.ports_requested = true;
    std::vector<process::RawListener> rows;
    try {
        rows = sources.listeners();
    } catch (const std::exception&) {
        return;
    }
    inputs.ports_available = true;
    for (const auto& row : rows) {
        inputs.ports.insert(row.port);
        if (!process::is_tailscale_address(row.address)) inputs.outside_tailscale.insert(row.port);
        if (row.pid > 0) inputs.holders[row.port].push_back(row.pid);
    }
}

Inputs capture(const Json& services, const Sources& sources) {
    Inputs inputs;
    bool ports = false, images = false;
    for (const auto& svc : services) {
        const auto type = probe_type(svc);
        if ((type == "http" && !sources.http) || (type == "tcp" && !sources.tcp) || (type == "cmd" && !sources.command))
            throw std::invalid_argument("active probe source missing");
        if (type == "process") images |= !svc.value("process_match", "").empty();
        else if (type != "http" && type != "tcp" && type != "cmd") ports = true;
    }
    if (ports) load_ports(inputs, sources);
    if (images && !sources.images) throw std::invalid_argument("image source missing");
    if (images) {
        try {
            for (const auto& image : sources.images())
                if (!image.empty()) inputs.images.insert(env::locale_lower_en_us(image));
        } catch (const std::exception&) {
            inputs.images.clear();
        }
    }
    return inputs;
}

Result probe(const Json& service, const Inputs& inputs, const Sources& sources) {
    const auto type = probe_type(service);
    if (type == "process") {
        const auto match = service.value("process_match", "");
        if (match.empty()) return {false, "not_configured", "process_match missing"};
        if (inputs.images.empty()) return {false, "failed", "host process listing unavailable"};
        const bool ok = inputs.images.contains(env::locale_lower_en_us(match));
        return {ok, ok ? "process" : "failed", match};
    }
    if (type == "http") {
        if (service.at("health").value("url", "").empty()) return {false, "failed", "http health url missing"};
        return sources.http(service);
    }
    if (type == "cmd") {
        if (service.at("health").value("command", "").empty()) return {false, "failed", "health.command is required for cmd health"};
        const bool ok = sources.command(service);
        return {ok, ok ? "cmd" : "failed", ok ? "exit 0" : "command failed"};
    }
    const auto ports = process::managed_ports_for_service(service);
    if (type == "tcp") {
        if (ports.empty()) return {false, "failed", "tcp health port missing"};
        const auto port = static_cast<int>(ports.front().port);
        const bool ok = sources.tcp(port);
        return {ok, ok ? "tcp" : "failed", "localhost:" + std::to_string(port)};
    }
    if (ports.empty()) return {false, "not_configured"};
    if (!inputs.ports_available) return {false, "failed", "port listing unavailable"};
    const auto& listening = process::uses_tailscale_serve(service) ? inputs.outside_tailscale : inputs.ports;
    std::string declared;
    for (const auto& entry : ports) {
        if (listening.contains(static_cast<int>(entry.port)))
            return {true, "port", entry.role + ":" + std::to_string(entry.port)};
        if (!declared.empty()) declared += ",";
        declared += std::to_string(entry.port);
    }
    return {false, "failed", "no configured port listening (" + declared + ")"};
}

void verify_owner(db::Database& database, const Json& service, const Inputs& inputs, Result& result) {
    if (!result.ok || !native_port(service) || inputs.holders.empty()) return;
    const auto pid = database.all("SELECT si.pid FROM service_instances si JOIN services s ON s.id=si.service_id "
                                  "WHERE s.code=?1 AND si.pid IS NOT NULL AND si.state IN ('running','pending') LIMIT 1",
                                  {service.at("code").get<std::string>()});
    if (pid.empty()) return;
    const auto recorded = db::as_integer(pid.front()[0]);
    if (!recorded) return;
    std::set<long long> seen;
    std::string owners;
    for (const auto& port : process::managed_ports_for_service(service)) {
        const auto it = inputs.holders.find(static_cast<int>(port.port));
        if (it == inputs.holders.end()) continue;
        for (const auto holder : it->second) {
            if (holder == *recorded) return;
            if (!seen.insert(holder).second) continue;
            if (!owners.empty()) owners += ",";
            owners += std::to_string(holder);
        }
    }
    if (!owners.empty()) result = {false, "failed", "declared port is held by pid " + owners +
                                 ", not the recorded pid " + std::to_string(*recorded)};
}

bool persist(db::Database& database, const std::string& code, const Result& r, Millis now, Millis heartbeat) {
    database.run("INSERT INTO service_instances(id,service_id,state,created_at,updated_at) "
                 "SELECT lower(hex(randomblob(16))),s.id,'pending',?2,?2 FROM services s WHERE s.code=?1 "
                 "AND NOT EXISTS (SELECT 1 FROM service_instances si WHERE si.service_id=s.id)", {code, now});
    database.run("UPDATE service_instances SET state=?2, last_seen_at=CASE WHEN ?2='running' THEN ?3 ELSE last_seen_at END,"
                 "reported_version=?4, updated_at=?3 WHERE service_id=(SELECT id FROM services WHERE code=?1)",
                 {code, std::string(r.ok ? "running" : "stopped"), now, r.reported_version ? db::Value(*r.reported_version) : db::Value{}});
    const auto rows = database.all("SELECT si.id FROM service_instances si JOIN services s ON s.id=si.service_id "
                                   "WHERE s.code=?1 LIMIT 1", {code});
    if (rows.empty()) return false;
    const auto& id = rows.front()[0];
    const auto latest = database.all("SELECT ok,probed_at FROM liveness_history WHERE service_instance_id=?1 "
                                     "ORDER BY probed_at DESC,id DESC LIMIT 1", {id});
    const bool changed = !latest.empty() && (db::as_integer(latest[0][0]) == 1) != r.ok;
    if (!changed && !latest.empty() && now - db::as_integer(latest[0][1]).value() < heartbeat) return false;
    Json detail{{"source", "health"}, {"reason", r.reason}, {"detail", r.detail ? Json(*r.detail) : Json()}};
    database.run("INSERT INTO liveness_history(service_instance_id,probed_at,ok,detail) VALUES(?1,?2,?3,?4)",
                 {id, now, Millis(r.ok), lapilli::json::stringify(detail)});
    return changed;
}

} // namespace

Snapshot unconfigured_pass(const Json& services, Millis interval, const std::function<Millis()>& now) {
    Snapshot next;
    next.started_at=now();
    next.interval_ms=interval;
    for (const auto& svc:services) {
        if (svc.contains("health") || svc.contains("process_match") ||
            !process::managed_ports_for_service(svc).empty()) throw std::invalid_argument("active service");
        auto result=probe(svc,Inputs{},Sources{});
        if (result.reason!="not_configured") throw std::logic_error("unexpected health result");
        next.services.emplace(svc.at("code").get<std::string>(),std::move(result));
    }
    next.completed_at=now();
    next.duration_ms=std::max<Millis>(0,*next.completed_at-*next.started_at);
    return next;
}

std::shared_ptr<const Snapshot> HealthPass::run(db::Database& database, const Json& catalog, Millis interval_ms,
                                                const Sources& sources) {
    std::lock_guard lock(writer_);
    auto next = std::make_shared<Snapshot>();
    next->started_at = sources.now();
    next->interval_ms = interval_ms;
    const auto& services = catalog.at("services");
    const auto monitor = catalog.value("monitor", Json::object());
    const auto limit = std::max(1, monitor.value("probe_concurrency", 8));
    const Millis heartbeat = Millis(monitor.value("liveness_heartbeat_sec", 300)) * 1000;
    auto inputs = capture(services, sources);
    std::vector<Result> results(services.size());
    std::atomic<std::size_t> cursor{0};
    {
        std::vector<std::jthread> workers;
        for (std::size_t n = 0; n < std::min<std::size_t>(limit, services.size()); ++n) {
            workers.emplace_back([&] {
                for (;;) {
                    const auto i = cursor.fetch_add(1);
                    if (i >= services.size()) return;
                    try {
                        results[i] = probe(services.at(i), inputs, sources);
                    } catch (...) {
                        results[i] = {false, "failed", "probe failed"};
                    }
                }
            });
        }
    }
    for (std::size_t i = 0; i < services.size(); ++i) {
        if (!inputs.ports_requested && results[i].ok && native_port(services.at(i))) {
            load_ports(inputs, sources);
            break;
        }
    }
    const auto now = sources.now();
    database.exec("BEGIN IMMEDIATE");
    try {
        for (std::size_t i = 0; i < services.size(); ++i) {
            const auto& svc = services.at(i);
            auto& result = results[i];
            const auto code = svc.at("code").get<std::string>();
            verify_owner(database, svc, inputs, result);
            if (result.reason != "not_configured" && persist(database, code, result, now, heartbeat))
                next->transitions.push_back(code + (result.ok ? ":up" : ":down"));
            next->services.emplace(code, std::move(result));
        }
        database.exec("COMMIT");
    } catch (...) {
        database.exec("ROLLBACK");
        throw;
    }
    next->completed_at = sources.now();
    next->duration_ms = std::max<Millis>(0, *next->completed_at - *next->started_at);
    current_.store(next);
    return next;
}

} // namespace excubitor::scanner
