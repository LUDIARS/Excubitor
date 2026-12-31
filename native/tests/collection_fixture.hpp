// Domain: test-environment
// Only included in excubitor-backend-fixture. HostCollector verifies the SQLite
// fixture marker and path before any sample can be written.
#pragma once
#include "backend/host_collector.hpp"
#include "backend/local_overview.hpp"
#include "backend/monitor_reads.hpp"
#include <atomic>
#include <lapilli/http/client.hpp>
#include <charconv>

namespace excubitor::test {
inline backend::PeerSnapshot saved_peer(db::Database& database, const std::string& id) {
    auto rows = database.all("SELECT status,payload FROM fixture_peers WHERE id=?", {id});
    if (rows.empty()) return {};
    if (rows.size() != 1) throw std::runtime_error("ambiguous peer");
    return {db::as_text(rows[0][0]).value(),lapilli::json::parse(db::as_text(rows[0][1]).value())};
}

class CollectionFixture {
    static memory::Millis now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    std::optional<backend::LocalHealthIntake> intake_;
    std::string url_;
public:
    struct View {
        std::atomic<std::shared_ptr<const backend::MonitorSnapshot>> current;
        void clear() { current.store(nullptr); }
    };
    std::shared_ptr<View> view = std::make_shared<View>();
    backend::HostCollector writer;
    lapilli::Json catalog = {{"services",lapilli::Json::array()},
        {"memory_monitor",{{"enabled",true},{"interval_sec",10},{"retention_hours",1},
        {"wsl",lapilli::Json::object()},{"default_service_rss_budget_mb",100},{"default_service_cpu_budget_pct",90}}}};
    explicit CollectionFixture(const std::string& root, bool supervised)
        : writer(root,backend::HostCollector::Store::fixture) {
        catalog["name"] = supervised ? "supervised-fixture" : "collection-fixture";
    }

    std::shared_ptr<const backend::MonitorReads> monitor_reads() const {
        auto reads = std::make_shared<backend::MonitorReads>();
        reads->now_ms = now;
        reads->catalog = std::make_shared<const lapilli::Json>(catalog);
        reads->snapshot = [state=view] { return state->current.load(); };
        return reads;
    }

    void enable_local_health(std::string_view value, int listener) {
        unsigned short port{};
        auto [end,ec] = std::from_chars(value.data(),value.data()+value.size(),port);
        if (ec!=std::errc{} || end!=value.data()+value.size() || !port || port==listener ||
            port==EXCUBITOR_OWNER_DENY_PORT) throw std::invalid_argument("invalid fixture port");
        url_ = "http://127.0.0.1:" + std::to_string(port) + "/health";
        catalog["services"].push_back(lapilli::Json{{"code","demo"},{"name","Demo"},{"runtime","native"},
            {"health",{{"type","http"},{"url",url_}}}});
        intake_.emplace(catalog);
    }

    std::optional<std::string> observe(const std::string& node) {
        db::Database store(writer.path(),db::Database::Mode::existing);
        scanner::Sources sources;
        sources.now = now;
        sources.listeners = [] {return std::vector<process::RawListener>{};};
        sources.http = [&](const lapilli::Json&) {
            lapilli::http::ClientRequest request;
            request.url = url_;
            request.max_body = 16384;
            request.timeout = std::chrono::seconds(2);
            const auto reply = lapilli::http::fetch(request);
            return scanner::http_result(reply.status,reply.header("content-type").value_or(""),reply.body);
        };
        return intake_.value().refresh(store,writer.path(),node,sources,saved_peer);
    }

    backend::HostCollector::Result tick() {
        auto result = writer.poll(catalog.at("memory_monitor"),now,[](memory::Millis) {
            return backend::HostReading{1024,256,1,{},{}};
        });
        if (result == backend::HostCollector::Result::stored)
            view->current.store(std::make_shared<const backend::MonitorSnapshot>(backend::MonitorSnapshot{now(),{}}));
        return result;
    }
};
} // namespace excubitor::test
