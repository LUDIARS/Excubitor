// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include <lapilli/json.hpp>
#include <chrono>
#include <stdexcept>

namespace excubitor::dmz {
// Dedicated listener. Never call a management route or resolve an upstream.
// Only the Monitor-only manifest subset is supported.
using lapilli::Json;
inline void check(bool valid) {
    if (!valid) throw std::invalid_argument("unavailable publication");
}
inline std::string html(const Json& value) {
    std::string out;
    for(char c:value.get<std::string>()) {
        if(c=='<') out+="&lt;";
        else if(c=='>') out+="&gt;";
        else if(c=='&') out+="&amp;";
        else out+=c;
    }
    return out;
}
inline Json snapshot(const Json& input) {
    Json projects=Json::array();
    for (const auto& p:input.at("projects").get_ref<const Json::array_t&>()) {
        Json components=Json::array();
        for(const auto& c:p.at("components").get_ref<const Json::array_t&>()) {
            Json row=Json::object();
            for (auto key:{"code","name","state"}) row[key]=c.at(key).get<std::string>();
            for (auto key:{"component","runtime","package_version","docker_id"}) {
                check(c.at(key).is_null() || c.at(key).is_string());
                row[key]=c.at(key);
            }
            for (auto key:{"port","last_seen_at","health_checked_at"}) {
                check(c.at(key).is_null() || c.at(key).is_number());
                row[key]=c.at(key);
            }
            check(c.at("host").is_null());
            row["host"]=nullptr;
            if (c.contains("disabled")) row["disabled"]=c.at("disabled").get<bool>();
            row["monitor_only"]=c.at("monitor_only").get<bool>();
            check(c.at("health_ok").is_null() || c.at("health_ok").is_boolean());
            row["health_ok"]=c.at("health_ok");
            const auto& git=c.at("git");
            for (auto key:{"branch","hash"}) {
                check(git.at(key).is_null() || git.at(key).is_string());
                row["git"][key]=git.at(key);
            }
            check(git.at("dirty").is_null() || git.at("dirty").is_boolean());
            row["git"]["dirty"]=git.at("dirty");
            components.push_back(std::move(row));
        }
        projects.push_back(Json{{"project_code",p.at("project_code").get<std::string>()},
            {"project_name",p.at("project_name").get<std::string>()},{"components",std::move(components)}});
    }
    return Json{{"projects",std::move(projects)}};
}
inline backend::RelayOptions views(std::function<std::string()> read) {
    using namespace backend;
    RelayOptions opts;
    opts.local=[read=std::move(read)](const LocalRequest& r)->LocalResponse {
        if (!r.verified_loopback || r.proxied || r.ambiguous || r.has_body ||
            browser_gate(r,false)!=BrowserGate::local) return {403,"text/plain","Denied"};
        if (r.method!="GET" && r.method!="HEAD") return {405,"text/plain","Method not allowed"};
        if (r.target!=r.path || (r.path!="/viewer/" && r.path!="/api/v1/viewer/services" &&
            r.path!="/viewer/apps/excubitor/" && r.path!="/viewer/apps/excubitor/snapshot" && r.path!="/health"))
            return {404,"text/plain","Not found"};
        try {
            const auto raw=read();
            check(raw.size()<=1048576);
            const auto doc=lapilli::json::parse(raw,{1048576,65536,32});
            check(doc.size()==5 && doc.at("version")==1 && doc.at("targets")==Json::array());
            const auto& list=doc.at("entries");
            check(list.is_array() && list.size()==1);
            const auto& entry=list.at(0);
            check(entry.size()==4 && entry.at("code")=="excubitor" && entry.at("name").is_string() &&
                entry.at("href")=="/viewer/apps/excubitor/" && entry.at("excludedReason").is_null());
            const auto data=snapshot(doc.at("monitor"));
            std::string body="<h1>Monitor · 閲覧専用</h1>";
            std::string status="unknown";
            bool found=false;
            for (const auto& p:data.at("projects")) {
                body+="<h2>"+html(p.at("project_name"))+"</h2>";
                for (const auto& c:p.at("components")) {
                    body+="<p>"+html(c.at("name"))+" · "+html(c.at("state"))+"</p>";
                    if (!found && c.at("code")=="excubitor") {
                        found=true;
                        const auto& state=c.at("state");
                        if (state=="running") status="up";
                        else if (state=="crashed" || state=="stopped") status="down";
                    }
                }
            }
            using namespace std::chrono;
            check(doc.at("expiresAt").is_number_integer() &&
                  doc.at("expiresAt")>duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
            if (r.path=="/health") return {200,"application/json",R"({"ok":true,"component":"viewer-dmz"})"};
            if (r.path=="/viewer/apps/excubitor/snapshot") return {200,"application/json",data.dump()};
            if (r.path=="/api/v1/viewer/services") {
                auto entries=list;
                entries[0]["status"]=status;
                return {200,"application/json",Json{{"services",entries}}.dump()};
            }
            if (r.path=="/viewer/") body="<h1>Viewer</h1><a href='/viewer/apps/excubitor/'>"+
                html(entry.at("name"))+"</a> · "+status;
            return {200,"text/html; charset=utf-8","<!doctype html><html lang=ja><meta charset=utf-8>"
                "<meta name=viewport content='width=device-width,initial-scale=1'><title>Excubitor Viewer</title>"
                "<main>"+body+"</main></html>"};
        } catch (...) { return {503,"text/plain","Publication unavailable"}; }
    };
    return opts;
}
} // namespace excubitor::dmz
