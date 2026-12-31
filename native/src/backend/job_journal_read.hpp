// Domain: http-api
#pragma once
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <lapilli/url.hpp>
#include <charconv>
#include <chrono>
#include <stdexcept>

namespace excubitor::journal {
using lapilli::Json;
struct Result { int status; Json body; };
inline Result fail(int status,const char* code) { return {status,Json{{"error",code}}}; }

inline Json primitive(const Json& input, const char* key, Json fallback = nullptr) {
    if (!input.is_object()) throw std::invalid_argument("object required");
    if (!input.contains(key) || input.at(key).is_null()) return fallback;
    const auto& v = input.at(key);
    if (!v.is_primitive()) throw std::invalid_argument("scalar required");
    return v;
}

inline Json iso(const Json& row, const char* key) {
    using namespace std::chrono;
    auto value = primitive(row,key);
    if (value.is_null()) return nullptr;
    if (!value.is_number_integer() || value < 0 || value > 253402300799999LL) throw std::invalid_argument("time");
    const sys_time<milliseconds> at{milliseconds(value.get<long long>())};
    auto day = floor<days>(at);
    year_month_day ymd(day);
    hh_mm_ss clock(at - day);
    auto pad = [](int n, int width = 2) {
        auto s = std::to_string(n);
        return std::string(width - s.size(),'0') + s;
    };
    return pad(int(ymd.year()),4) + "-" + pad(unsigned(ymd.month())) + "-" + pad(unsigned(ymd.day())) +
        "T" + pad(clock.hours().count()) + ":" + pad(clock.minutes().count()) + ":" + pad(clock.seconds().count()) +
        "." + pad(clock.subseconds().count(),3) + "Z";
}

inline bool contains_marker(const Json& value, const std::string& marker) {
    if (value.is_string()) return value.get_ref<const std::string&>().find(marker) != std::string::npos;
    if (value.is_structured()) {
        for (const auto& child : value) if (contains_marker(child, marker)) return true;
    }
    return false;
}

inline Json receipt(const Json& job) {
    const auto& target = job.at("target");
    const auto obs = job.contains("observation") && !job.at("observation").is_null() ? job.at("observation") : Json::object();
    Json containers = Json::array();
    if (obs.contains("containers")) {
        if (!obs.at("containers").is_array()) throw std::invalid_argument("containers");
        for (const auto& c : obs.at("containers"))
            containers.push_back(Json{{"name",c.at("name").get<std::string>()},{"exit_code",primitive(c,"exit_code")}});
    }
    Json result{{"operation_id",primitive(job,"id")},{"job_id",primitive(job,"jobId")},{"target_id",primitive(target,"id")},
                {"runner",primitive(job,"runner")},{"kind",primitive(target,"kind")},{"submission",primitive(job,"submission")},
                {"release",primitive(job,"release")},{"resource_id",primitive(job,"resourceId")},
                {"provider_state",primitive(obs,"state")},{"containers",containers},{"created_at",iso(job,"createdAt")},
                {"deadline",iso(job,"deadline")},{"submitted_at",iso(job,"submittedAt")},{"observed_at",iso(job,"observedAt")},
                {"provider_created_at",iso(obs,"createdAt")},{"started_at",iso(obs,"startedAt")},{"stopped_at",iso(obs,"stoppedAt")},
                {"stop_requested_at",iso(job,"stopRequestedAt")},{"released_at",iso(job,"releasedAt")},{"issue",primitive(job,"issue")}};
    for (auto k : {"operation_id","job_id","target_id","runner","kind","submission","release","created_at","deadline"})
        if (!result.at(k).is_string()) throw std::invalid_argument("incomplete receipt");
    for (const auto* source : {&job, &obs}) {
        const auto secret = primitive(*source,"launchToken");
        if (secret.is_string() && !secret.get<std::string>().empty() &&
            contains_marker(result,secret.get<std::string>()))
            throw std::invalid_argument("unsafe receipt");
    }
    return result;
}

// Caller owns the current SQLite transaction.
inline Result project_jobs(db::Database& db,bool detail,std::string_view suffix,
                           bool active,std::int64_t limit,std::int64_t offset) {
    std::string sql=R"SQL(SELECT json_object(
        'id',id,'jobId',job_id,'runner',runner,'submission',submission,'release',release,
        'resourceId',resource_id,'issue',issue,'createdAt',created_at,'deadline',deadline,
        'submittedAt',submitted_at,'observedAt',observed_at,'stopRequestedAt',stop_requested_at,
        'releasedAt',released_at,'target',json_object('id',json_extract(target,'$.id'),
        'kind',json_extract(target,'$.kind')),'observation',json_object(
        'state',json_extract(observation,'$.state'),'createdAt',json_extract(observation,'$.createdAt'),
        'startedAt',json_extract(observation,'$.startedAt'),'stoppedAt',json_extract(observation,'$.stoppedAt'),
        'containers',json(ifnull(json_extract(observation,'$.containers'),'[]')))),target_id
        FROM aws_compute_jobs )SQL";
    std::vector<db::Value> params;
    if (detail) {
        sql+="WHERE id=?1";
        params={std::string(suffix)};
    } else {
        if (active) sql+="WHERE release IN ('pending','requested') ";
        sql+="ORDER BY created_at DESC,id DESC LIMIT ?1 OFFSET ?2";
        params={limit,offset};
    }
    Json items=Json::array();
    for (const auto& row:db.all(sql,params)) {
        auto item=receipt(lapilli::json::parse(std::get<std::string>(row.at(0)),{1u<<20,131072,48}));
        const auto id=item.at("operation_id").get<std::string>();
        if (id.empty() || id.size()>64 || id.find_first_not_of("0123456789abcdef-")!=id.npos ||
            item.at("target_id")!=std::get<std::string>(row.at(1)))
            throw std::invalid_argument("journal mismatch");
        if (db.all("SELECT 1 FROM aws_compute_jobs WHERE id=?1 AND length(launch_token)>0 AND (inputs IS NULL OR inputs='' OR json_valid(inputs)) "
                   "AND instr(?2,launch_token)=0 AND instr(?2,coalesce(nullif(json_extract(observation,"
                   "'$.launchToken'),''),launch_token))=0",{id,lapilli::json::stringify(item)}).size()!=1)
            throw std::invalid_argument("unsafe receipt");
        items.push_back(std::move(item));
    }
    if (!detail) return {200,Json{{"jobs",std::move(items)}}};
    if (items.empty()) return fail(404,"job_not_found");
    return {200,items.at(0)};
}

// The caller must check the transport and its own authorization before opening the database.
inline Result read_jobs(const std::string& file, std::string_view suffix) {
    const bool detail=suffix.starts_with('/');
    bool active=false;
    std::int64_t limit=50, offset=0;
    const auto invalid=fail(400,"invalid_query");
    if (detail) {
        suffix.remove_prefix(1);
        if (suffix.empty() || suffix.size()>64 || suffix.find_first_not_of("0123456789abcdef-")!=suffix.npos)
            return fail(404,"job_not_found");
    } else if (!suffix.empty()) {
        if (!suffix.starts_with('?')) return invalid;
        suffix.remove_prefix(1);
        unsigned seen=0;
        while (!suffix.empty()) {
            const auto end=suffix.find('&');
            const auto pair=suffix.substr(0,end);
            auto eq=pair.find('=');
            if (eq==pair.npos) return invalid;
            // Split first, decode once, then apply the same whitelist and duplicate checks.
            const auto key = lapilli::url::decode_uri_component(pair.substr(0,eq));
            const auto field = lapilli::url::decode_uri_component(pair.substr(eq+1));
            if (!key || !field) return invalid;
            const std::string_view name = *key, value = *field;
            unsigned bit=name=="active"?1u:name=="limit"?2u:name=="offset"?4u:0u;
            if (!bit || (seen&bit)) return invalid;
            seen|=bit;
            if (name=="active") {
                if (value!="true" && value!="false") return invalid;
                active=value=="true";
            } else {
                if (value.empty() || value.find_first_not_of("0123456789")!=value.npos) return invalid;
                auto& n=name=="limit"?limit:offset;
                const auto result=std::from_chars(value.data(),value.data()+value.size(),n);
                if (result.ec!=std::errc{} || n>(name=="limit"?100:1000000) || limit<1) return invalid;
            }
            if (end==suffix.npos) break;
            suffix.remove_prefix(end+1);
        }
    }
    try {
        db::Database db(file,db::Database::Mode::read_only);
        // Fixed column projection. Keep launch material, inputs and target configuration out
        // of the result set. Use the same read transaction for marker checks.
        db.exec("BEGIN");
        return project_jobs(db,detail,suffix,active,limit,offset);
    } catch (const std::exception&) { return fail(500,"aws_compute_internal_error"); }
}

} // namespace excubitor::journal
