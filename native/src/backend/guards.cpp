// Domain: http-api
// @spec Excubitor の C++ 移行 (native/) / 段5h で変えたもの
#include "backend/guards.hpp"

#include "backend/cf_tunnel_routes.hpp"
#include "backend/intrusion_routes.hpp"
#include "backend/netwatch_routes.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "daily/daily_scheduler.hpp"
#include "memory/store.hpp"
#include "process/exec_capture.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>

#include <chrono>

namespace excubitor::backend {

using lapilli::Json;

Guards::Guards(GuardOptions options)
    : options_(std::move(options)), netwatch_(netwatch_options()), blocks_(block_options()), filter_(filter_options()), entrance_(entrance_options()) {}

Guards::~Guards() { stop(); }

std::function<void(int level, const std::string& message, const Json& fields)> Guards::logger(const char* name) const {
    return [this, name](int level, const std::string& message, const Json& fields) { options_.log(name, level, message, fields); };
}

netwatch::NetwatchOptions Guards::netwatch_options() const {
    netwatch::NetwatchOptions out;
    out.catalog = [this] { return *options_.catalog->get(); };
    out.env = options_.env;
    out.root = options_.root;
    out.now_ms = options_.now_ms;
    out.log = logger("excubitor.netwatch");
    out.read_connections = [this](const std::atomic<bool>& cancel) {
        return process::safe_exec("netstat", {"-ano"}, options_.root, std::chrono::seconds(10), &cancel);
    };
    out.processes = [this] {
        std::vector<netwatch::ProcessRow> rows;
        if (const auto snapshot = options_.monitor->processes().fresh()) {
            for (const auto& process : snapshot->processes) rows.push_back({process.pid, process.ppid, process.name});
        }
        return rows;
    };
    out.service_roots = [this] {
        std::vector<netwatch::ServiceRoot> roots;
        for (const auto& [code, instance] : memory::running_instances(*options_.database)) {
            if (instance.pid) roots.push_back({code, *instance.pid});
        }
        return roots;
    };
    out.own_pid = options_.own_pid;
    return out;
}

netwatch::BlockOptions Guards::block_options() const {
    netwatch::BlockOptions out;
    out.catalog = [this] { return *options_.catalog->get(); };
    out.env = options_.env;
    out.root = options_.root;
    out.own_programs = options_.own_programs;
    out.entries = {options_.new_id, options_.now_ms};
    out.log = logger("excubitor.netwatch.block");
    return out;
}

dnsfilter::DnsFilterOptions Guards::filter_options() {
    dnsfilter::DnsFilterOptions out;
    out.catalog = [this] { return *options_.catalog->get(); };
    out.env = options_.env;
    out.root = options_.root;
    out.entries = {options_.new_id, options_.now_ms};
    // The names it finds name the destinations of the traffic watch.
    out.on_answer = [this](const std::string& name, const std::vector<std::string>& addresses) { netwatch_.record_dns({name, addresses}); };
    out.log = logger("excubitor.dns-filter");
    return out;
}

intrusion::RuntimeOptions Guards::entrance_options() {
    intrusion::RuntimeOptions out;
    out.catalog = [this] { return *options_.catalog->get(); };
    out.env = options_.env;
    out.root = options_.root;
    out.logs_root = options_.logs_root;
    out.allowed_hosts = [this] { return allowed_hosts(); };
    out.vault_values = [this](const std::vector<std::string>& names) { return vault_values(names); };
    out.fetch = [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); };
    out.send = [](const std::string& webhook, const std::string& message) {
        daily::send_discord_webhook(webhook, message, [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); });
    };
    out.processes = [this] { return options_.monitor->processes().fresh(); };
    out.network = [this] { return std::optional(netwatch_.snapshot()); };
    out.now_ms = options_.now_ms;
    out.new_id = options_.new_id;
    out.log = options_.log;
    return out;
}

std::vector<std::string> Guards::allowed_hosts() const {
    std::vector<std::string> out;
    const Json status = options_.settings->cf_tunnel_status();
    for (const Json& host : fields::list(status, "allowed_hostnames")) {
        if (host.is_string()) out.push_back(lapilli::text::ascii_lower(host.get<std::string>()));
    }
    return out;
}

Json Guards::vault_values(const std::vector<std::string>& names) const {
    return options_.vault->with([&names](auto& vault) { return vault.values_of(names); });
}

void Guards::add_routes(ApiRouter& router) {
    add_netwatch_routes(router, [this] { return netwatch_.snapshot(); }, blocks_);
    add_dns_filter_routes(router, filter_);
    CfTunnelDeps broker;
    broker.env = options_.env;
    broker.vault_values = [this](const std::vector<std::string>& names) { return vault_values(names); };
    broker.allowed = [this] { return allowed_hosts(); };
    broker.runtime_config = [this](const std::string& service) { return options_.settings->runtime_config(service); };
    broker.save_runtime_config = [this](const std::string& service, const std::optional<Json>& value) { return options_.settings->save_runtime_config(service, value); };
    broker.check_route = [this](const std::string& hostname, const std::string& service) { entrance_.check_route(hostname, service); };
    broker.fetch = [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); };
    broker.log = options_.log;
    add_cf_tunnel_routes(router, std::move(broker));
    add_intrusion_routes(router, entrance_, options_.now_ms);
    SecurityReportDeps reports;
    reports.folder = node_path::join(options_.root, "data/security-reports");
    reports.exists = [this](const std::string& code) { return find_service(*options_.catalog->get(), code) != nullptr; };
    reports.new_id = options_.new_id;
    reports.now_ms = options_.now_ms;
    add_security_report_routes(router, std::move(reports));
}

void Guards::start(std::function<void(const std::string& error)> failed) {
    netwatch_.start();
    blocks_.start();
    filter_.start();
    if (!entrance_.configured()) return;
    starting_ = std::thread([this, failed = std::move(failed)] {
        try {
            entrance_.start();
        } catch (const std::exception& error) {
            failed(error.what());
        }
    });
}

void Guards::stop() {
    entrance_.cancel();
    if (starting_.joinable()) starting_.join();
    entrance_.stop();
    filter_.stop();
    blocks_.stop();
    netwatch_.stop();
}

} // namespace excubitor::backend
