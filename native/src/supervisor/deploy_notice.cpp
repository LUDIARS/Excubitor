// Domain: local-control
#include "supervisor/deploy_notice.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/url.hpp>

#include <cmath>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace excubitor::supervisor {

struct DeployNotifier::Shared {
    Fetch fetch;
    std::mutex mutex;
    /** Cleared when the notifier goes. */
    Log log;

    void warn(const std::string& code, const std::string& error) {
        std::lock_guard lock(mutex);
        if (log) log(40, "service deployment dispatch failed", Json{{"code", code}, {"err", error}});
    }
};

std::optional<std::string> record_deployment(db::Database& database, const ServiceDeployed& deployed) {
    if (!deployed.git_hash) return std::nullopt;
    const auto rows = database.all("SELECT git_hash FROM service_deployments WHERE service_code = ?1", {deployed.code});
    database.run(
        "INSERT INTO service_deployments (service_code, git_hash, updated_at) VALUES (?1, ?2, unixepoch() * 1000) "
        "ON CONFLICT(service_code) DO UPDATE SET git_hash = excluded.git_hash, updated_at = excluded.updated_at",
        {deployed.code, *deployed.git_hash});
    if (rows.empty()) return std::nullopt;
    auto previous = db::as_text(rows[0][0]);
    return previous == deployed.git_hash ? std::nullopt : previous;
}

lapilli::http::ClientRequest concordia_request(const env::Reader& env, const std::string& path, const Json& body) {
    std::string base = env.get("EXCUBITOR_CONCORDIA_URL").value_or("");
    if (base.empty()) base = "http://127.0.0.1:11111";
    if (base.back() != '/') base += '/';
    const auto parsed = lapilli::url::parse(base);
    const auto url = parsed ? parsed->resolve(path) : std::nullopt;
    if (!url) throw std::runtime_error("Invalid URL");
    const double timeout = lapilli::js_math::js_to_number(env.get("EXCUBITOR_CONCORDIA_TIMEOUT_MS").value_or("10000"));
    lapilli::http::ClientRequest request;
    request.method = "POST";
    request.url = url->href();
    request.headers.emplace_back("content-type", "application/json");
    const std::string token = env.get("EXCUBITOR_CONCORDIA_DISPATCH_TOKEN").value_or("");
    if (!token.empty()) request.headers.emplace_back("x-excubitor-token", token);
    request.body = lapilli::json::stringify(body);
    request.timeout = std::chrono::milliseconds(std::isfinite(timeout) && timeout > 0 ? static_cast<long long>(timeout) : 10000);
    return request;
}

DeployNotifier::DeployNotifier(db::Database& database, const env::Reader& env, Fetch fetch, Log log)
    : database_(database), env_(env), shared_(std::make_shared<Shared>()) {
    shared_->fetch = std::move(fetch);
    shared_->log = std::move(log);
}

DeployNotifier::~DeployNotifier() {
    std::lock_guard lock(shared_->mutex);
    shared_->log = nullptr;
}

void DeployNotifier::service_started(const ServiceDeployed& deployed) {
    try {
        const auto previous = record_deployment(database_, deployed);
        if (!previous) return;
        Json body = Json::object();
        body["code"] = deployed.code;
        body["previousHash"] = *previous;
        body["currentHash"] = *deployed.git_hash;
        body["version"] = deployed.version;
        body["startedAt"] = deployed.started_at;
        body["restartCount"] = deployed.restart_count;
        std::thread([shared = shared_, code = deployed.code, request = concordia_request(env_, "/v1/events/service-deployed", body)] {
            try {
                const auto response = shared->fetch(request);
                if (!response.ok()) shared->warn(code, "HTTP " + std::to_string(response.status));
            } catch (const std::exception& error) {
                shared->warn(code, error.what());
            }
        }).detach();
    } catch (const std::exception& error) {
        shared_->warn(deployed.code, error.what());
    }
}

} // namespace excubitor::supervisor
