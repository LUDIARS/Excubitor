// Domain: http-api
#include "backend/daily_save.hpp"
#include "daily/daily_store.hpp"

namespace excubitor::backend {
namespace {
using lapilli::Json;

LocalResponse reply(int status,const Json& value) {
    return {status,"application/json; charset=utf-8",lapilli::json::stringify(value)};
}

std::string type(const Json& v) {
    if (v.is_number()) return "number";
    return v.type_name();
}

// Same flattened form/field error envelope as DailySettingsSchema.
// Do not reflect unknown keys, submitted values or parser/SQL diagnostics.
LocalResponse invalid(const Json& input) {
    Json form=Json::array(),fields=Json::object();
    if (!input.is_object()) form.push_back("Expected object, received "+type(input));
    else {
        for (auto it=input.begin();it!=input.end();++it)
            if (it.key()!="enabled" && it.key()!="time" && it.key()!="timezone") {
                form.push_back("Unrecognized key(s) in object");
                break;
            }
        for (const std::string key:{"enabled","time","timezone"}) {
            const bool flag=key=="enabled";
            if (!input.contains(key)) fields[key]={"Required"};
            else if (flag?!input.at(key).is_boolean():!input.at(key).is_string())
                fields[key]={std::string("Expected ")+(flag?"boolean":"string")+", received "+type(input.at(key))};
            else if (!flag) {
                Json one={{"enabled",false},{"time","06:00"},{"timezone","UTC"}};
                one[key]=input.at(key);
                try { (void)daily::parse_daily_settings(one); }
                catch (const std::invalid_argument&) { fields[key]={key=="time"?"Invalid":"Invalid IANA timezone"}; }
            }
        }
    }
    return reply(400,Json{{"error","invalid_settings"},{"detail",{{"formErrors",form},{"fieldErrors",fields}}}});
}

bool recovery_pending(db::Database& database) {
    // Match dailyRuns().some(...) on the newest thirty *payloads*, not the
    // denormalized status column. Parse every row before allowing a write.
    bool blocked=false;
    for (const auto& row:database.all("SELECT payload FROM daily_update_runs ORDER BY started_at DESC LIMIT 30")) {
        const auto run=lapilli::json::parse(std::get<std::string>(row.at(0)));
        if (run.at("status")=="failed" && !run.at("checkpoint").is_null()) blocked=true;
    }
    return blocked;
}
}

static LocalResponse save_settings(const std::string& path,std::string_view body,bool require_idle) {
    try {
        const auto input=lapilli::json::try_parse(body);
        if (!input) return invalid(nullptr);
        daily::DailySettings settings;
        try { settings=daily::parse_daily_settings(*input); }
        catch (const std::invalid_argument&) { return invalid(*input); }

        auto success=reply(200,Json{{"settings",daily::daily_settings_json(settings)}});
        db::Database database(path,db::Database::Mode::existing);
        database.exec("PRAGMA trusted_schema=OFF; BEGIN IMMEDIATE");
        if (require_idle && !database.all("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1").empty()) {
            database.exec("ROLLBACK");
            return reply(503,Json{{"error","daily_update_active"}});
        }
        if (settings.enabled && recovery_pending(database)) {
            database.exec("ROLLBACK");
            return reply(409,Json{{"error","recovery_requires_attention"},
                {"detail","Restore the affected service before enabling automatic updates"}});
        }
        daily::DailyStore store(database);
        store.save_settings(settings);
        database.exec("COMMIT");
        return success;
    } catch (const std::exception&) {
        // SQLite rolls back uncommitted work on close. Never retry a write
        // through the child, including on an ambiguous COMMIT failure.
        return reply(500,Json{{"error","internal_server_error"},{"message","Daily settings unavailable"}});
    }
}

// The standalone store contract permits edits during a run. The supervisor
// additionally excludes active runs under the same write transaction.
LocalResponse daily_save(const std::string& path,std::string_view body) {
    return save_settings(path,body,false);
}
LocalResponse supervised_daily_save(const std::string& path,std::string_view body) {
    return save_settings(path,body,true);
}

LocalResponse daily_recover(const std::string& path,const std::string& id) {
    try {
        db::Database database(path,db::Database::Mode::existing);
        database.exec("PRAGMA trusted_schema=OFF");
        if (daily::DailyStore(database).retry_recovery(id)) return reply(202,Json{{"accepted",true}});
        return reply(409,Json{{"error","recovery_unavailable_or_busy"}});
    } catch (const std::exception&) {
        return reply(500,Json{{"error","internal_server_error"},{"message","Daily recovery unavailable"}});
    }
}
} // namespace excubitor::backend
