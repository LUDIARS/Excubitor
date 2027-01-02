// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <lapilli/url.hpp>

namespace excubitor::backend {
// Return the complete legacy shape only when every selected row can be
// disclosed. No text from prompts, process output, repository or audit fields
// enters the result set. Filtering is applied before the limit and safety check.
inline LocalResponse run_history(const LocalRequest& request,const std::string& path,
                                 const lapilli::Json& catalog) {
    using lapilli::Json;
    const LocalResponse unavailable{503,"application/json",R"({"error":"history_unavailable"})"};
    const LocalResponse invalid{400,"application/json",R"({"error":"invalid_query"})"};
    auto valid=[](std::string_view id){
        return !id.empty() && id.size()<=128 &&
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")==id.npos;
    };
    std::string task;
    auto suffix=std::string_view(request.target).substr(request.path.size());
    if(!suffix.empty() && suffix!="?") {
        constexpr std::string_view key="?error_task_id=";
        if(!suffix.starts_with(key)) return invalid;
        auto decoded=lapilli::url::decode_uri_component(suffix.substr(key.size()));
        if(!decoded || (!decoded->empty() && !valid(*decoded))) return invalid;
        task=*decoded;
    }
    try {
        db::Database source(path,db::Database::Mode::read_only);
        source.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
        std::string query=R"SQL(SELECT id,error_task_id,service_code,agent,state,triggered_by='manual',
            started_at,finished_at,exit_code,action_type,created_at,
            prompt IS NULL AND stdout_tail IS NULL AND stderr_tail IS NULL AND branch IS NULL
            AND commit_hash IS NULL AND pr_url IS NULL AND verify_result IS NULL AND error_message IS NULL
            FROM auto_fix_runs )SQL";
        std::vector<db::Value> args;
        if(!task.empty()){ query+="WHERE error_task_id=?1 "; args.emplace_back(task); }
        query+="ORDER BY created_at DESC LIMIT 50";
        auto runs=Json::array();
        for(const auto& row:source.all(query,args)){
            const auto& id=std::get<std::string>(row.at(0));
            const auto& tid=std::get<std::string>(row.at(1));
            const auto& code=std::get<std::string>(row.at(2));
            const auto& state=std::get<std::string>(row.at(4));
            const auto& action=std::get<std::string>(row.at(9));
            if(!valid(id) || !valid(tid) || !valid(code) || std::get<std::string>(row.at(3))!="claude-code" ||
                (state!="pending" && state!="running" && state!="succeeded" && state!="verifying" && state!="fixed" && state!="failed") ||
                (action!="fix" && action!="investigate") || std::get<std::int64_t>(row.at(11))!=1) return unavailable;
            int matches=0;
            for(const auto& svc:catalog.at("services")) if(svc.at("code")==code) ++matches;
            if(matches!=1) return unavailable;
            Json actor=nullptr;
            if(!std::holds_alternative<std::monostate>(row.at(5))){
                if(std::get<std::int64_t>(row.at(5))!=1) return unavailable;
                actor="manual";
            }
            auto number=[&](std::size_t i)->Json{
                if(std::holds_alternative<std::monostate>(row.at(i))) return nullptr;
                return std::get<std::int64_t>(row.at(i));
            };
            runs.push_back(Json{{"id",id},{"error_task_id",tid},{"service_code",code},{"agent","claude-code"},
                {"state",state},{"triggered_by",actor},{"prompt",nullptr},{"started_at",number(6)},
                {"finished_at",number(7)},{"exit_code",number(8)},{"stdout_tail",nullptr},{"stderr_tail",nullptr},
                {"branch",nullptr},{"commit_hash",nullptr},{"pr_url",nullptr},{"verify_result",nullptr},
                {"error_message",nullptr},{"action_type",action},{"created_at",number(10)}});
        }
        return {200,"application/json",lapilli::json::stringify(Json{{"runs",std::move(runs)}})};
    } catch(const std::exception&){return unavailable;}
}
} // namespace excubitor::backend
