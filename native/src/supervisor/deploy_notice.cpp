// Domain: local-control
#include "supervisor/deploy_notice.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace excubitor::supervisor {

namespace {

Json notice_of(const ServiceDeployed& deployed, const std::string& previous) {
    Json body = Json::object();
    body["code"] = deployed.code;
    body["previousHash"] = previous;
    body["currentHash"] = *deployed.git_hash;
    body["version"] = deployed.version;
    body["startedAt"] = deployed.started_at;
    body["restartCount"] = deployed.restart_count;
    return body;
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

std::optional<std::string> record_deployment(db::SharedDatabase& database, const ServiceDeployed& deployed) {
    if (!deployed.git_hash) return std::nullopt;
    std::optional<std::string> previous;
    database.transaction([&](db::Database& db) {
        const auto rows = db.all("SELECT git_hash FROM service_deployments WHERE service_code = ?1", {deployed.code});
        if (!rows.empty()) previous = db::as_text(rows[0][0]);
        if (previous == deployed.git_hash) previous.reset();
        db.run("INSERT INTO service_deployments (service_code, git_hash, updated_at) VALUES (?1, ?2, unixepoch() * 1000) "
               "ON CONFLICT(service_code) DO UPDATE SET git_hash = excluded.git_hash, updated_at = excluded.updated_at",
               {deployed.code, *deployed.git_hash});
        if (!previous) return;
        db.run("INSERT INTO deploy_notices (service_code, body, created_at) VALUES (?1, ?2, ?3)",
               {deployed.code, lapilli::json::stringify(notice_of(deployed, *previous)), now_ms()});
    });
    return previous;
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

DeployNotifier::DeployNotifier(db::SharedDatabase& database, const env::Reader& env, Fetch fetch, Log log, DeployNoticeTimes times)
    : database_(database), env_(env), fetch_(std::move(fetch)), log_(std::move(log)), times_(times), thread_([this] { run(); }) {}

DeployNotifier::~DeployNotifier() {
    closing_ = true;
    {
        std::lock_guard lock(mutex_);
    }
    wake_.notify_all();
    thread_.join();
}

void DeployNotifier::service_started(const ServiceDeployed& deployed) {
    try {
        if (!record_deployment(database_, deployed)) return;
        {
            std::lock_guard lock(mutex_);
            fresh_ = true;
        }
        wake_.notify_all();
    } catch (const std::exception& error) {
        log_(40, "service deployment could not be recorded", Json{{"code", deployed.code}, {"err", error.what()}});
    }
}

void DeployNotifier::run() {
    auto wait = times_.first_wait;
    while (!closing_) {
        {
            std::lock_guard lock(mutex_);
            if (fresh_) wait = times_.first_wait;
            fresh_ = false;
        }
        bool done = false;
        try {
            done = send_waiting();
        } catch (const std::exception& error) {
            log_(40, "service deployment notices could not be read", Json{{"err", error.what()}});
        }
        std::unique_lock lock(mutex_);
        const auto called = [this] { return closing_ || fresh_; };
        if (done) {
            wake_.wait(lock, called);
        } else {
            wake_.wait_for(lock, wait, called);
            wait = (std::min)(wait * 2, times_.last_wait);
        }
    }
}

bool DeployNotifier::send_waiting() {
    const auto rows = database_.with([](db::Database& db) { return db.all("SELECT id, service_code, body, created_at FROM deploy_notices ORDER BY id"); });
    for (const auto& row : rows) {
        const Notice notice{db::as_integer(row[0]).value_or(0), db::as_text(row[1]).value_or(""), db::as_text(row[2]).value_or(""), db::as_integer(row[3]).value_or(0)};
        // Away for one is away for all of them.
        if (closing_ || !send(notice)) return false;
    }
    return database_.with([](db::Database& db) { return db.all("SELECT 1 FROM deploy_notices LIMIT 1").empty(); });
}

bool DeployNotifier::send(const Notice& notice) {
    if (notice.created_at < now_ms() - times_.keep.count()) {
        warn(notice, "service deployment notice given up", "too old");
        forget(notice);
        return true;
    }
    lapilli::http::ClientResponse response;
    try {
        auto request = concordia_request(env_, "/v1/events/service-deployed", lapilli::json::parse(notice.body));
        request.cancel = &closing_;
        response = fetch_(request);
    } catch (const std::exception& error) {
        if (!closing_) warn(notice, "service deployment dispatch failed", error.what());
        return false;
    }
    if (response.ok()) {
        forget(notice);
        return true;
    }
    const std::string said = "HTTP " + std::to_string(response.status);
    if (response.status == 400) {
        // The same words are never taken later.
        warn(notice, "service deployment notice given up", said);
        forget(notice);
        return true;
    }
    warn(notice, "service deployment dispatch failed", said);
    return true;
}

void DeployNotifier::forget(const Notice& notice) {
    database_.with([&notice](db::Database& db) { db.run("DELETE FROM deploy_notices WHERE id = ?1", {notice.id}); });
    told_.erase(notice.id);
}

void DeployNotifier::warn(const Notice& notice, const std::string& message, const std::string& error) {
    auto& told = told_[notice.id];
    if (told == error) return;
    told = error;
    log_(40, message, Json{{"code", notice.code}, {"err", error}});
}

} // namespace excubitor::supervisor
