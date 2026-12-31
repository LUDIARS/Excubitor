// Domain: local-control
// Thread-safety: thread-safe (Delivery locks its map; handle() runs one request at a time)
#pragma once
#ifdef __linux__
#include "supervisor/request.hpp"
#include "supervisor/concordia_policy.hpp"
#include "secrets/config_store.hpp"
#include "vault/settings.hpp"
#include "process/public_env.hpp"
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
#include <map>
#include "process/service_spawn.hpp"

namespace excubitor::supervisor::settings {
// The presentation field is the entire autonomous write surface. Vault
// visibility and legacy secret:false do not grant any management actions.
inline std::string type(const std::string& key) {
    if (key=="DISPLAY_LABEL") return "label";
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
    if (kind=="label") {
        require(value.size()<=96 && value.find_first_not_of(" ")!=value.npos &&
                value.find_first_of("/\\:@<>") == value.npos &&
                std::none_of(value.begin(),value.end(),[](unsigned char c){return c<32 || c==127;}));
    }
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

// Keep evidence only for known, non-secret presentation fields. A supervisor
// restart, adoption, or missing sample never implies that a save took effect.
class Delivery {
    std::mutex guard;
    std::map<long long,std::string> labels;
public:
    void launched(long long pid,const process::EnvList& env) noexcept {
        try {
            const std::lock_guard lock(guard);
            labels.erase(pid);
            if (const auto value=process::lookup_env(env,"DISPLAY_LABEL"))
                labels.emplace(pid,lapilli::crypto::sha256_hex(*value));
        } catch (...) {}
    }
    void exited(long long pid) {
        const std::lock_guard lock(guard);
        labels.erase(pid);
    }
    Json confirmed(long long pid,const std::string& label) {
        const std::lock_guard lock(guard);
        if (!labels.contains(pid)) return nullptr;
        return labels.at(pid)==lapilli::crypto::sha256_hex(label);
    }
};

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
                   const std::function<std::optional<long long>(const std::string&)>& current,bool restricted,Delivery& delivery,
                   const std::function<void()>& check_stopped,const env::Reader& environment,const Json& provided) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    std::string actor="unknown",target="unknown",operation="denied",key,site;
    const auto trace=lapilli::crypto::random_hex(12);
    auto audit=[&](const std::string& outcome,const std::string& marker="") {
        Json data{{"outcome",outcome},{"operation",operation},{"name",key},{"site",site},{"trace",trace}};
        if (!marker.empty()) data["receipt"]=marker;
        db.run("INSERT INTO audit_log(actor,action,target_type,target_id,payload) VALUES(?1,'settings.access','service',?2,?3)",
            {actor,target,data.dump()});
    };
    try {
        const auto& input=request.parameters;
        if (input.at("op")==approval) {
            operation=approval;
            require(backend && request.code=="concordia" && input.size()==2);
            const auto service=lookup(request.code).value();
            require(service.at("runtime")=="native" && !service.value("disabled",false));
            const auto claims=authorization(environment,input.at("token").get_ref<const std::string&>());
            actor="owner";
            site=claims.at("site").get<std::string>();
            target="concordia";
            key="CONCORDIA_MODE";
            const auto marker=lapilli::crypto::sha256_hex(claims.at("jti").get<std::string>());
            require(db.all("SELECT 1 FROM audit_log WHERE action='settings.access' AND instr(payload,?1)>0 LIMIT 1",{marker}).empty());
            if (!config.value().contains("settingsSite"))
                require(db.all("SELECT 1 FROM audit_log WHERE action='settings.access' AND actor='owner' "
                    "AND target_id='concordia' AND json_extract(payload,'$.operation')='authorize-concordia-mode' "
                    "AND json_extract(payload,'$.outcome')='ok' LIMIT 1").empty());
            check_stopped();
            audit("requested",marker);
            register_policy(environment,config,claims,[&] {
                check_stopped();
                require(lookup(request.code)==service);
            });
            audit("ok");
            return {{"status",200},{"result",{{"authorized",true}}}};
        }
        auto claims=authenticate(config,input.at("token").get_ref<const std::string&>(),environment);
        const auto code=claims.at("service").get<std::string>();
        const auto sub=claims.at("sub").get<std::string>();
        const auto op=input.at("op").get<std::string>();
        const bool dots=restricted && backend && sub=="dots";
        const bool discover=dots && op=="mcp-rights" && input.size()==2 && request.code=="by-grant";
        require((discover || code==request.code) && !code.empty() && code.size()<=96 &&
                code.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==code.npos);
        const auto local=config.value().at("settingsSite").get<std::string>();
        require(!local.empty() && local.size()<=96 && local.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==local.npos);
        site=local;
        require(claims.at("site")==site);
        const auto& policy=config.value().at("settingsPolicy").at(code);
        bool owner=sub=="owner" && backend;
        const bool read=dots && claims.at("scope")==Json::array({"settings:read"});
        const auto scope=owner?"vault:manage":read?"settings:read":"settings:write";
        require((owner || sub=="concordia" || dots) && claims.at("scope")==Json::array({scope}) &&
                has(policy.at("subjects").at(sub),scope));
        actor=sub;
        target=code;
        const auto& actions=policy.at("allow").at(sub);
        const std::string action=discover?(read?"mcp-status":"mcp-write"):op;
        const bool initial=action=="bind-concordia-mode";
        require(initial==(claims.value("action","")=="bind-concordia-mode"));
        require(initial || action=="describe" || action=="mcp-status" || action=="set-secret" ||
                action=="set-public" || action=="mcp-write");
        operation=action;
        if (!owner) require(claims.at("action")==action);
        if (action=="describe" || action=="mcp-status") require(actions.at(action)==true);
        else if (!owner) {
            const auto requested=claims.at("key").get<std::string>();
            if (requested.size()<=128 && policy.at("public").contains(requested) &&
                requested.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")==requested.npos)
                key=requested;
            require(requested=="DISPLAY_LABEL" && has(actions.at(action),requested));
        }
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
        if (initial) {
            key="CONCORDIA_MODE";
            require(owner && code=="concordia" && input.size()==2 && claims.at("key")==key &&
                    claims.at("valueSha256")==lapilli::crypto::sha256_hex("org") &&
                    has(actions.at(action),key) && !ephemeral.contains(key) &&
                    defaults.value("CONCORDIA_MODE","org")=="org" && defaults.value("CONCORDIA_GEN5_MODE","org")=="org");
            const auto marker=lapilli::crypto::sha256_hex(claims.at("jti").get<std::string>());
            require(db.all("SELECT 1 FROM audit_log WHERE action='settings.access' AND instr(payload,?1)>0 LIMIT 1",{marker}).empty());
            check_stopped();
            audit("requested",marker);
            vault::bind_concordia_mode(shared,[&] {
                check_stopped();
                require(lookup(code)==service && now()<date(claims,"exp"));
            });
            audit("ok");
            return {{"status",200},{"result",{{"saved",true},{"bound",true}}}};
        }
        auto required=[&](const std::string& name){return std::find(names.begin(),names.end(),name)!=names.end();};
        auto temporary=[&](const std::string& name){return ephemeral.contains(name) || runtime_env::reserved(name) ||
            runtime_env::upper(name).ends_with("_TOKEN");};
        auto writable=[&](const std::string& name){return !(code=="concordia" && name=="CONCORDIA_MODE") && required(name) && runtime_env::injectable(name) &&
            !temporary(name) && type(name).empty() && has(policy.at("secrets"),name) && name!="CERNERE_TRUSTED_PROXIES";};
        auto declared=[&](const std::string& name){return required(name) || defaults.contains(name);};
        // The start takes these while nothing is bound in the Vault.
        auto supplied=[&](const Json& state,const std::string& name){return state.at("bound")==false &&
            process::public_value(service,provided,name).state==process::PublicValue::State::usable;};
        auto result=vault::with_settings(shared,code,[&](vault::SettingsView& view)->Json {
            require(now()<date(claims,"exp") && lookup(code)==service);
            if (op=="mcp-status") {
                require(read && input.size()==2);
                operation=op;
                auto missing=Json::array(), temporary_names=Json::array(), unresolved=Json::array();
                for (const auto& name:names) {
                    if (!runtime_env::injectable(name) && name!="NODE_ENV") continue;
                    if (temporary(name)) temporary_names.push_back(name);
                    else if (!type(name).empty() || name=="CERNERE_TRUSTED_PROXIES") {
                        if (!view.public_values.contains(name) && !defaults.contains(name)) missing.push_back(name);
                    } else {
                        const auto state=view.metadata(name);
                        if (supplied(state,name)) continue;
                        if (state.at("effective").is_null()) unresolved.push_back(name);
                        else if (state.at("effective")==false) missing.push_back(name);
                    }
                }
                Json status={{"service",code},{"state",current(code)?"running":"stopped"},
                             {"missing",missing},{"runtimeRequired",temporary_names}};
                if (!unresolved.empty()) status["peerUnverified"]=unresolved;
                return status;
            }
            if (op=="describe") {
                require(owner && input.size()==2);
                operation=op;
                Json fields=Json::array(), missing=Json::array();
                const auto pid=current(code);
                std::set<std::string> keys(names.begin(),names.end());
                if (code=="concordia" && has(actions.value("bind-concordia-mode",Json::array()),"CONCORDIA_MODE"))
                    keys.insert("CONCORDIA_MODE");
                for (const auto& item:policy.at("public").items()) if (!type(item.key()).empty() && declared(item.key())) keys.insert(item.key());
                for (const auto& name:keys) {
                    if (!runtime_env::injectable(name) && name!="NODE_ENV") continue;
                    Json field={{"name",name},{"required",required(name)},{"type","secret"},{"editable",false},
                                {"registered",false},{"revision",0}};
                    field["applied"]=pid ? Json(nullptr) : Json(false);
                    if (temporary(name)) {
                        field["type"]="ephemeral";
                        field["effective"]=nullptr;
                        field["source"]="runtime";
                    } else if (!type(name).empty() || name=="CERNERE_TRUSTED_PROXIES") {
                        const bool saved=view.public_values.contains(name);
                        field["type"]=name=="CERNERE_TRUSTED_PROXIES"?"routing":type(name);
                        field["registered"]=saved;
                        field["bound"]=declared(name);
                        field["source"]=saved?"settings":"catalog";
                        const auto value=saved ? view.public_values.at(name) : defaults.value(name,Json(nullptr));
                        bool valid=value.is_string() && !value.get_ref<const std::string&>().empty();
                        if (saved) {
                            try { validate(service,policy,name,value.get<std::string>()); }
                            catch (...) { valid=false; }
                        }
                        field["effective"]=valid;
                        if (pid && valid && name=="DISPLAY_LABEL") field["applied"]=delivery.confirmed(*pid,value.get<std::string>());
                        field["editable"]=view.local_writer && policy.at("public").contains(name) &&
                            !type(name).empty() && has(actions.value("set-public",Json::array()),name);
                    } else {
                        field.update(view.metadata(name));
                        if (supplied(field,name)) {
                            field["effective"]=true;
                            field["source"]="catalog";
                        }
                        if (runtime_env::authority(name) || (code=="concordia" && name=="CONCORDIA_MODE")) field["type"]="authority";
                        field["editable"]=field.at("editable")==true && writable(name) &&
                            has(actions.value("set-secret",Json::array()),name);
                    }
                    if (required(name) && field.at("effective")==false) missing.push_back(name);
                    fields.push_back(field);
                }
                return Json{{"fields",fields},{"missing",missing},{"running",bool(pid)}};
            }
            require(op=="set-public" || op=="mcp-write" || (owner && op=="set-secret"));
            auto name=input.at("name").get<std::string>();
            auto& value=input.at("value").get_ref<const std::string&>();
            require(input.size()==(op=="set-secret"?5u:4u) && !temporary(name) && !value.empty() &&
                    value.size()<=16384 && value.find('\0')==value.npos && value.find_first_not_of(" \t\n\r")!=value.npos &&
                    !value.starts_with("v4.public.") && !value.starts_with("v4.local."));
            require(view.local_writer && declared(name) && has(actions.at(op),name));
            if (op!="set-secret") {
                if (!owner) require(name=="DISPLAY_LABEL" && view.metadata(name).at("bound")==false);
                validate(service,policy,name,value);
            }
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
