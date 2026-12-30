// Domain: local-control
#pragma once
#ifdef __linux__
#include "supervisor/request.hpp"
#include "secrets/config_store.hpp"
#include "vault/settings.hpp"
#include "process/startup_env.hpp"
#include "process/port_rules.hpp"
#include "common/runtime_env.hpp"
#include "db/sqlite.hpp"
#include <lapilli/crypto.hpp>
#include <portus/paseto.hpp>
#include <portus/text.hpp>
#include <chrono>
#include <mutex>
#include <algorithm>
#include <regex>

namespace excubitor::supervisor::settings {
inline void require(bool ok) { if (!ok) throw std::runtime_error("settings denied"); }
inline bool has(const Json& items,const std::string& name) {
    return items.is_array() && std::find(items.begin(),items.end(),Json(name))!=items.end();
}
inline std::int64_t now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
inline std::int64_t date(const Json& obj,const char* name) {
    return portus::parse_iso8601_ms(obj.at(name).get<std::string>()).value();
}

inline Json authenticate(secrets::ConfigStore& config,const std::string& token) {
    auto issuer=config.service_runtime_config("excubitor").value().at("runtimeIssuer");
    auto time=now();
    require(date(issuer,"validUntil")>time && date(issuer,"validUntil")<=time+300000 &&
            issuer.at("revoked").is_array());
    for (auto& id:issuer.at("revoked")) require(id.is_string());
    auto keys=portus::parse_paseto_key_set(portus::Json::parse(issuer.dump()));
    require(!keys.keys.empty() && keys.keys.size()==issuer.at("keys").size());
    portus::PasetoVerifyOptions options;
    options.now_ms=time;
    options.audience="excubitor";
    Json claims;
    for (auto& key:keys.keys) {
        if (auto result=portus::paseto_v4_public_verify(token,key.key,options)) {
            claims=lapilli::json::parse(result->payload.dump());
            break;
        }
    }
    auto iat=date(claims,"iat"),exp=date(claims,"exp");
    auto id=claims.at("jti").get<std::string>();
    require(iat>0 && iat<=time && time<exp && exp-iat<=300000 &&
            (!claims.contains("nbf") || date(claims,"nbf")<=time) &&
            claims.at("iss")=="cernere" && claims.at("kind")=="settings" && claims.at("aud")=="excubitor" &&
            !id.empty() && id.size()<=128 && !has(issuer.at("revoked"),id));
    return claims;
}

inline std::string type(const std::string& key) {
    if (key=="PORT" || key=="LISTEN_PORT") return "port";
    if (key=="HOST" || key=="LISTEN_HOST") return "loopback";
    if (key=="APP_ENV" || key=="CERNERE_ENV" || key=="NODE_ENV") return "environment";
    if (key=="PUBLIC_URL" || key=="FRONTEND_URL" || key=="BASE_URL" || key=="CERNERE_PUBLIC_URL") return "https";
    return {};
}
inline void validate(const Json& service,const Json& policy,const std::string& key,const std::string& value) {
    const auto kind=type(key);
    require(!kind.empty() && !value.empty() && value.size()<=256 &&
            has(policy.at("public").at(key),value) && !service.value("ephemeral_env",Json::object()).contains(key));
    if (kind=="environment") require(value=="production" || value=="staging" || value=="test" || value=="development");
    if (kind=="loopback") require(value=="127.0.0.1" || value=="::1");
    if (kind=="https") {
        static const std::regex origin(R"(^https://[a-z0-9][a-z0-9.-]*\.[a-z]{2,63}$)");
        require(std::regex_match(value,origin) && value.find("..")==value.npos);
    }
    if (kind=="port") {
        const auto ports=process::managed_ports_for_service(service);
        require(ports.size()==1 && ports.front().port>=1024 && ports.front().port<=65535 &&
                value==std::to_string(ports.front().port));
    }
}

inline Json applied(const Json& service,secrets::ConfigStore& config,vault::Vault& shared) {
    const auto code=service.at("code").get<std::string>();
    const auto& cfg=config.value();
    if (!cfg.contains("settingsPolicy") || !cfg.at("settingsPolicy").contains(code)) return service;
    const auto& policy=cfg.at("settingsPolicy").at(code);
    if (policy.at("public").empty()) return service;
    return vault::with_settings(shared,code,[&](vault::SettingsView& view){
        Json configured=service;
        for (const auto& [name,value]:view.public_values.items()) {
            validate(service,policy,name,value.get<std::string>());
            configured["env"][name]=value;
        }
        return configured;
    });
}

inline Json handle(const Request& request,secrets::ConfigStore& config,vault::Vault& shared,db::Database& db,
                   const std::function<std::optional<Json>(const std::string&)>& lookup,bool backend,
                   const std::function<bool(const std::string&)>& running,bool restricted) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    std::string actor="unknown",target="unknown",operation="denied",key;
    auto audit=[&](const std::string& outcome,const std::string& marker="") {
        Json data{{"outcome",outcome},{"operation",operation},{"name",key}};
        if (!marker.empty()) data["receipt"]=marker;
        db.run("INSERT INTO audit_log(actor,action,target_type,target_id,payload) VALUES(?1,'settings.access','service',?2,?3)",
            {actor,target,data.dump()});
    };
    try {
        const auto& input=request.parameters;
        auto claims=authenticate(config,input.at("token").get_ref<const std::string&>());
        const auto code=claims.at("service").get<std::string>();
        const auto sub=claims.at("sub").get<std::string>();
        const auto op=input.at("op").get<std::string>();
        const bool dots=restricted && backend && sub=="dots";
        const bool discover=dots && op=="mcp-rights" && input.size()==2 && request.code=="by-grant";
        require((discover || code==request.code) && !code.empty() && code.size()<=96 &&
                code.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==code.npos);
        const auto& policy=config.value().at("settingsPolicy").at(code);
        bool owner=sub=="owner" && backend;
        const bool read=dots && claims.at("scope")==Json::array({"settings:read"});
        const auto scope=owner?"vault:manage":read?"settings:read":"settings:write";
        require((owner || sub=="concordia" || dots) && claims.at("scope")==Json::array({scope}) &&
                has(policy.at("subjects").at(sub),scope));
        actor=sub;
        target=code;
        const auto service=lookup(code).value();
        require(service.at("runtime")=="native" && !service.value("disabled",false));
        if (discover) {
            operation="mcp-rights";
            audit("ok");
            return {{"status",200},{"result",{{"scope",scope},{"service",code}}}};
        }
        if (dots) require((read && op=="mcp-status") || (!read && op=="mcp-write"));
        else require(!op.starts_with("mcp-"));
        auto infisical=config.service_infisical(code);
        if (!infisical && service.contains("infisical")) infisical=service.at("infisical");
        const auto names=process::required_env_keys(service,infisical);
        const auto ephemeral=service.value("ephemeral_env",Json::object());
        const auto defaults=service.value("env",Json::object());
        auto required=[&](const std::string& name){return std::find(names.begin(),names.end(),name)!=names.end();};
        auto temporary=[&](const std::string& name){return ephemeral.contains(name) || runtime_env::reserved(name) ||
            runtime_env::upper(name).ends_with("_TOKEN");};
        auto writable=[&](const std::string& name){return required(name) && runtime_env::injectable(name) &&
            !temporary(name) && type(name).empty() && has(policy.at("secrets"),name) && name!="CERNERE_TRUSTED_PROXIES";};
        auto result=vault::with_settings(shared,code,[&](vault::SettingsView& view)->Json {
            require(now()<date(claims,"exp") && lookup(code)==service);
            if (op=="mcp-status") {
                require(read && input.size()==2);
                operation=op;
                auto missing=Json::array(), temporary_names=Json::array();
                for (const auto& name:names) {
                    if (!runtime_env::injectable(name) && name!="NODE_ENV") continue;
                    if (temporary(name)) temporary_names.push_back(name);
                    else if (!type(name).empty() || name=="CERNERE_TRUSTED_PROXIES") {
                        if (!view.public_values.contains(name) && !defaults.contains(name)) missing.push_back(name);
                    } else if (!view.metadata(name).at("decryptable").get<bool>()) missing.push_back(name);
                }
                return {{"service",code},{"state",running(code)?"running":"stopped"},
                    {"missing",missing},{"runtimeRequired",temporary_names}};
            }
            if (op=="describe") {
                require(owner && input.size()==2);
                operation=op;
                Json fields=Json::array();
                std::set<std::string> keys(names.begin(),names.end());
                for (const auto& item:policy.at("public").items()) if (!type(item.key()).empty()) keys.insert(item.key());
                for (const auto& name:keys) {
                    if (!runtime_env::injectable(name) && name!="NODE_ENV") continue;
                    Json field={{"name",name},{"required",required(name)},{"type","secret"},{"editable",false},
                                {"registered",false},{"revision",0}};
                    if (temporary(name)) field["type"]="ephemeral";
                    else if (!type(name).empty()) {
                        field["type"]=type(name);
                        field["registered"]=view.public_values.contains(name) || defaults.contains(name);
                        field["source"]=view.public_values.contains(name)?"settings":"catalog";
                        field["editable"]=policy.at("public").contains(name);
                    } else {
                        field.update(view.metadata(name));
                        field["editable"]=field.at("editable")==true && writable(name);
                    }
                    fields.push_back(field);
                }
                return Json{{"fields",fields}};
            }
            require(op=="set-public" || op=="mcp-write" || (owner && op=="set-secret"));
            auto name=input.at("name").get<std::string>();
            auto& value=input.at("value").get_ref<const std::string&>();
            require(input.size()==(op=="set-secret"?5u:4u) && !temporary(name) && !value.empty() &&
                    value.size()<=16384 && value.find('\0')==value.npos && value.find_first_not_of(" \t\n\r")!=value.npos &&
                    !value.starts_with("v4.public.") && !value.starts_with("v4.local."));
            if (op!="set-secret") validate(service,policy,name,value);
            else require(writable(name) && input.at("revision").is_number_integer());
            operation=op;
            key=name;
            std::string marker;
            if (!owner) {
                require(claims.at("key")==name && claims.at("valueSha256")==lapilli::crypto::sha256_hex(value));
                for (auto label:{"run","step"}) require(claims.at(label).is_string() && !claims.at(label).get_ref<const std::string&>().empty());
                marker=lapilli::crypto::sha256_hex(claims.at("jti").get<std::string>());
                require(db.all("SELECT 1 FROM audit_log WHERE action='settings.access' AND instr(payload,?1)>0 LIMIT 1",{marker}).empty());
            }
            // Durable receipt before mutation. Never retry an uncertain write.
            audit("requested",marker);
            if (op=="set-secret") view.save_secret(name,value,input.at("revision").get<long long>());
            else view.public_values[name]=value;
            return Json{{"saved",true}};
        });
        audit("ok");
        return {{"status",200},{"result",result}};
    } catch (...) {
        try { audit("denied"); } catch (...) {}
        return {{"status",403},{"error","denied"}};
    }
}
}
#endif
