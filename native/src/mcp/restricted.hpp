// Domain: mcp-server
#pragma once
#include "backend/settings_ui.hpp"
#include "common/health_proof.hpp"
#include <lapilli/json.hpp>

namespace excubitor::mcp {
namespace restricted {
using namespace excubitor::backend;
using lapilli::Json;

inline LocalResponse denied() {
    return {403,"application/json",R"({"error":"denied"})"};
}
inline LocalResponse rpc(std::string_view body,std::string_view grant) {
    // Verify even discovery and notifications. The supervisor derives the only
    // allowed tool and service from the signed grant and its live policy.
    auto access=local_control::service_settings({{"service","by-grant"},{"op","mcp-rights"},{"token",grant}});
    if (access.at("status")!=200) return denied();
    const auto& rights=access.at("result");
    const auto& code=rights.at("service");
    const bool read=rights.at("scope")=="settings:read";
    const std::string tool=read?"excubitor_startup_status":"excubitor_set_public";
    auto message=lapilli::json::parse(body,{32768,1024,12});
    if (!message.is_object() || message.at("jsonrpc")!="2.0") return denied();
    const auto method=message.at("method").get<std::string>();
    const auto params=message.value("params",Json::object());
    if (method=="notifications/initialized" && !message.contains("id")) return {202,"application/json",""};
    const auto& id=message.at("id");
    if (!id.is_number_integer() && !(id.is_string() && id.get_ref<const std::string&>().size()<=64 &&
        id.get_ref<const std::string&>().find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos)) return denied();
    Json reply={{"jsonrpc","2.0"},{"id",id}};
    auto& result=reply["result"];
    if (method=="initialize") {
        auto version=params.at("protocolVersion").get<std::string>();
        if (version!="2025-03-26" && version!="2025-06-18" && version!="2025-11-25") version="2025-06-18";
        result={{"protocolVersion",version},{"capabilities",{{"tools",Json::object()}}},
                {"serverInfo",{{"name","excubitor"},{"version","1.0"}}}};
    } else if (method=="tools/list") {
        Json props={{"service",{{"type","string"},{"enum",Json::array({code})}}}};
        auto required=Json::array({"service"});
        if (!read) {
            props["name"]={{"type","string"},{"maxLength",128}};
            props["value"]={{"type","string"},{"maxLength",256}};
            required.push_back("name");
            required.push_back("value");
        }
        Json schema={{"type","object"},{"additionalProperties",false},{"properties",props},{"required",required}};
        Json entry={{"name",tool},{"inputSchema",schema},{"annotations",{{"readOnlyHint",read},{"openWorldHint",false}}},
                    {"description",read?"起動状態と不足名。値は返さない。":"事前に許可された公開設定を次回起動に反映する。"}};
        result={{"tools",Json::array({entry})}};
    } else if (method=="tools/call") {
        const auto& args=params.at("arguments");
        if (params.at("name")!=tool || !args.is_object() || args.size()!=(read?1u:3u) ||
            args.at("service")!=code || (!read && (!args.at("name").is_string() || !args.at("value").is_string()))) return denied();
        auto input=args;
        input["token"]=grant;
        input["op"]=read?"mcp-status":"mcp-write";
        auto answer=local_control::service_settings(input);
        if (answer.at("status")!=200) return denied();
        result={{"content",Json::array({Json{{"type","text"},{"text",answer.at("result").dump()}}})},
                {"structuredContent",answer.at("result")},{"isError",false}};
    } else if (method=="ping") result=Json::object();
    else return denied();
    return {200,"application/json",reply.dump()};
}

inline bool install(RelayOptions& options,const std::string& key) {
    if (key.empty() || !options.local || !options.settings || options.access_guard || options.host!="127.0.0.1") return false;
    auto internal=std::move(options.local);
    options.local=[](const LocalRequest&)->std::optional<LocalResponse>{return denied();};
    options.monitor_read={};
    options.isolated_control={};
    options.isolated_mcp={};
    options.body_bytes=32768;
    options.settings=[key,internal=std::move(internal)](const LocalRequest& r,std::string_view body,
                                                       std::string_view grant)->LocalResponse {
        try {
            if (r.path=="/health") {
                if (r.origin || r.fetch_site || r.has_body || r.method!="GET" || !health_proof::consume(key,grant)) return denied();
                auto response=internal(r);
                if (!response || response->status!=200) return denied();
                auto full=lapilli::json::parse(response->body);
                if (full.at("instance_token")!=key) return denied();
                Json data=Json::object();
                for (auto name:{"ok","service","pid","native_ready"}) data[name]=full.at(name);
                data["proof"]=health_proof::response(key,grant,data.dump());
                return {200,"application/json",data.dump()};
            }
            if (r.path=="/mcp") {
                if (r.method!="POST" || !r.json_media || !r.has_body || grant.size()>8192 || r.origin || r.fetch_site) return denied();
                return rpc(body,grant);
            }
            return ui::settings_route(r,body,grant);
        } catch (...) { return denied(); }
    };
    return true;
}
}
}
