// Domain: http-api
#include "backend/daily_read.hpp"
#include "daily/daily_store.hpp"
#include <stdexcept>

namespace excubitor::backend {
namespace {
using lapilli::Json;

const Json& text(const Json& object,const char* key,bool nullable=false) {
    const auto& value=object.at(key);
    if (!value.is_string() && !(nullable && value.is_null()))
        throw std::invalid_argument("unexpected daily run field");
    return value;
}

// src/update/daily/types.ts DailyRun. Never copy a checkpoint, a catalog
// snapshot inside it, or arbitrary additional fields into the HTTP response.
Json public_run(const Json& run) {
    const auto& events=run.at("events");
    const auto& checkpoint=run.at("checkpoint");
    const auto& status=text(run,"status");
    if (!events.is_array() || (!checkpoint.is_null() && !checkpoint.is_object()) ||
        (status!="running" && status!="succeeded" && status!="failed"))
        throw std::invalid_argument("unexpected daily run");
    Json visible=Json::array();
    for (const auto& event:events) {
        visible.push_back(Json{{"repository",text(event,"repository")},{"status",text(event,"status")},
                               {"detail",text(event,"detail")}});
    }
    return Json{{"id",text(run,"id")},{"day",text(run,"day")},{"startedAt",text(run,"startedAt")},
                {"finishedAt",text(run,"finishedAt",true)},{"status",status},{"events",std::move(visible)},
                {"notification",text(run,"notification",true)},{"recoveryPending",!checkpoint.is_null()}};
}
}

std::optional<LocalResponse> daily_read(const std::string& path,bool standalone) {
    try {
        db::Database database(path,db::Database::Mode::read_only);
        database.exec("PRAGMA busy_timeout=300; PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
        daily::DailyStore store(database);
        auto settings=store.read_settings();
        // Intl resolves the system UTC alias to UTC. A stored timezone is
        // returned verbatim, including an explicit Etc/UTC.
        if ((settings.timezone=="Etc/UTC" || settings.timezone=="Etc/GMT") &&
            database.all("SELECT 1 FROM daily_update_state WHERE id=1").empty()) settings.timezone="UTC";
        Json runs=Json::array();
        for (const auto& row:database.all("SELECT payload FROM daily_update_runs ORDER BY started_at DESC LIMIT 30")) {
            const auto& raw=std::get<std::string>(row.at(0));
            runs.push_back(public_run(lapilli::json::parse(raw)));
        }
        database.exec("COMMIT");
        LocalResponse response;
        response.body=lapilli::json::stringify(Json{{"settings",daily::daily_settings_json(settings)},
                                                   {"runs",std::move(runs)}});
        return response;
    } catch (const std::exception&) {
        // Do not include SQL, JSON parse errors or stored data in diagnostics.
        if (!standalone) return std::nullopt;
        return LocalResponse{503,"application/json",R"({"error":"observation_unavailable"})"};
    }
}
} // namespace excubitor::backend
