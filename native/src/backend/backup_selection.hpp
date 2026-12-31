// Domain: http-api
#pragma once
#include "backend/backup_stamp.hpp"
#include <lapilli/json.hpp>
#include <set>
#include <vector>

namespace excubitor::backup_selection {
enum class Purpose { drill, restore };
enum class Outcome { invalid, unavailable, no_complete, incomplete, missing_database, selected };
struct Selection {
    Outcome outcome;
    std::string stamp{};
    std::vector<std::string> databases{};
};

// Takes the generations array of an already authorized, immutable status response.
// Selection does not prove decryptability, reserve a target or authorize a restore.
inline Selection select(Purpose purpose,const lapilli::Json& body,const lapilli::Json& rows) {
    const auto known=[](const std::string& name){return name=="concordia" || name=="revisor";};
    if (!body.is_object() || (purpose==Purpose::restore && !body.contains("database")))
        return {Outcome::invalid};
    std::string database,requested;
    for (auto it=body.begin();it!=body.end();++it) {
        if (!it->is_string()) return {Outcome::invalid};
        if (it.key()=="database") {
            database=it->get<std::string>();
            if (!known(database)) return {Outcome::invalid};
        } else if (it.key()=="generation") {
            requested=it->get<std::string>();
            try {
                if (!backup_schedule::parse_stamp(requested)) return {Outcome::invalid};
            } catch (const std::runtime_error&) { return {Outcome::invalid}; }
        } else return {Outcome::invalid};
    }
    if (!rows.is_array()) return {Outcome::unavailable};
    std::string previous;
    const lapilli::Json* chosen=nullptr;
    try {
        for (const auto& row:rows) {
            const auto stamp=row.at("stamp").get<std::string>();
            const auto state=row.at("state").get<std::string>();
            if (!backup_schedule::parse_stamp(stamp) || (!previous.empty() && previous<=stamp) ||
                (state!="complete" && state!="incomplete" && state!="failed"))
                return {Outcome::unavailable};
            previous=stamp;
            if (state=="complete" && !chosen && (requested.empty() || stamp==requested))
                chosen=&row;
        }
        if (!chosen) return {requested.empty()?Outcome::no_complete:Outcome::incomplete};
        const auto& entries=chosen->at("databases");
        if (!entries.is_array()) return {Outcome::unavailable};
        std::set<std::string> present;
        for (const auto& item:entries) {
            const auto name=item.at("name").get<std::string>();
            if (!known(name) || !present.insert(name).second) return {Outcome::unavailable};
        }
        std::vector<std::string> targets;
        if (database.empty()) targets={"concordia","revisor"};
        else targets={database};
        for (const auto& name:targets)
            if (!present.contains(name)) return {Outcome::missing_database};
        return {Outcome::selected,chosen->at("stamp").get<std::string>(),std::move(targets)};
    } catch (const lapilli::Json::exception&) { return {Outcome::unavailable}; }
      catch (const std::runtime_error&) { return {Outcome::unavailable}; }
}
} // namespace excubitor::backup_selection
