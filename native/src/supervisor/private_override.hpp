// Domain: local-control
#pragma once
#ifdef __linux__
#include "local_control/private_peer.hpp"
#include "supervisor/settings.hpp"

namespace excubitor::supervisor::settings {
inline constexpr auto private_action="replace-private";

inline bool principal(const std::string& text) {
    return !text.empty() && text.size()<=96 &&
        text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.:")==text.npos;
}

// A deployment decision, never taken from the caller, catalog, or a WebUI.
// A fresh issuer snapshot is part of the signed action, as in owner approval.
// authenticate() rejects grants containing runtimeIssuer on all general paths.
inline Json private_grant(const Json& pin,const std::string& token,const Json& config) {
    require(pin.size()==7 && pin.at("allow").is_object() && token.size()<=4096);
    for (auto field:{"site","source","owner","org","kid"})
        require(principal(pin.at(field).get<std::string>()));
    require(!config.contains("settingsSite") || config.at("settingsSite")==pin.at("site"));
    const Json root={{"keys",pinned_keys(pin)}};
    check_key(root,pin);
    const auto keys=portus::parse_paseto_key_set(portus::Json::parse(root.dump()));
    portus::PasetoVerifyOptions options;
    options.audience="excubitor";
    options.now_ms=now();
    const auto signed_action=portus::paseto_v4_public_verify(token,keys.keys.front().key,options).value();
    const auto snapshot=lapilli::json::parse(signed_action.payload.dump()).at("runtimeIssuer");
    check_key(snapshot,pin);
    const auto claims=verify(snapshot,token);
    for (auto field:{"site","source","owner","org","kid"}) require(claims.at(field)==pin.at(field));
    require(claims.at("sub")=="owner" && claims.at("action")==private_action &&
            claims.at("scope")==Json::array({"vault:manage"}) &&
            claims.at("amr")==Json::array({"webauthn-uv","mtls"}) &&
            date(claims,"exp")-date(claims,"iat")<=90000 &&
            date(snapshot,"validUntil")==date(claims,"exp") && snapshot.size()==3 &&
            snapshot.at("revoked").size()<=128);
    const auto runtime=config.value("serviceRuntimeConfigs",Json::object()).value("excubitor",Json::object());
    if (runtime.contains("runtimeIssuer")) {
        const auto& local=runtime.at("runtimeIssuer");
        check_key(local,pin);
        // The Concordia-only grant is never used as authority here. Respect
        // its recorded revocations even after that separate purpose expires.
        if (local.contains("purpose")) require(local.at("purpose")==binding);
        else (void)verify(local,token);
        require(local.at("revoked").is_array());
        for (const auto& id:local.at("revoked"))
            require(id.is_string() && id!=claims.at("jti"));
    }
    return claims;
}

inline void private_field(const Json& service,const Json& provided,const Json& config,
                          const std::string& name,const std::string& value,const Json& format) {
    const auto code=service.at("code").get<std::string>();
    require(service.at("runtime")=="native" && !service.value("disabled",false) &&
            runtime_env::injectable(name) && runtime_env::upper(name)==name &&
            !runtime_env::reserved(name) && !runtime_env::authority(name) && !name.ends_with("_TOKEN") &&
            !process::is_public_setting_name(name) && type(name).empty() &&
            name!="CERNERE_TRUSTED_PROXIES" && name!="CONCORDIA_MODE" &&
            !service.value("env",Json::object()).contains(name) &&
            !service.value("ephemeral_env",Json::object()).contains(name) && !provided.contains(name));
    const auto policies=config.value("settingsPolicy",Json::object());
    require(policies.is_object());
    if (policies.contains(code)) {
        const auto& policy=policies.at(code);
        const auto& actions=policy.at("allow").at("owner");
        require(has(policy.at("subjects").at("owner"),"vault:manage") && has(policy.at("secrets"),name) &&
                has(actions.at(private_action),name) && !has(actions.value("set-secret",Json::array()),name) &&
                policy.at("public").is_object() && !policy.at("public").contains(name));
    }
    require(!value.empty() && value.size()<=4096 && value.find_first_not_of(' ')!=value.npos &&
            !value.starts_with("v4.public.") && !value.starts_with("v4.local.") &&
            std::none_of(value.begin(),value.end(),[](unsigned char c){return c<32 || c==127;}));
    // Some native launchers consume an image ID through a Vault binding
    // without declaring it in required_env. Never accept tags or commands.
    if (name.ends_with("_IMAGE")) {
        require(format=="image-id" && value.size()==71 && value.starts_with("sha256:") &&
                value.find_first_not_of("0123456789abcdef",7)==value.npos);
    } else {
        const auto names=process::required_env_keys(service,std::nullopt);
        require(format=="secret" && std::find(names.begin(),names.end(),name)!=names.end());
    }
}

inline Json replace_private(const Request& request,const env::Reader& environment,db::Database& db,
                            secrets::ConfigStore& config,vault::Vault& shared,
                            const std::function<Json()>& lookup,const std::function<Json()>& provided,
                            const std::function<void()>& ready) {
    const auto& input=request.parameters;
    const auto trace=lapilli::crypto::random_hex(12);
    std::string target="unknown",key,site,actor="unknown";
    auto audit=[&](const char* outcome,const std::string& receipt="") {
        Json data={{"outcome",outcome},{"operation",private_action},{"name",key},{"site",site},{"trace",trace}};
        if (!receipt.empty()) data["receipt"]=receipt;
        require(!db.moved() && db.run("INSERT INTO audit_log(actor,action,target_type,target_id,payload) "
            "VALUES(?1,'settings.access','service',?2,?3)",{actor,target,data.dump()})==1);
    };
    try {
        require(environment.get("EXCUBITOR_RESTRICTED")=="1" && input.size()==5 &&
                local_control::installed_peer(request.peer_pid,"excubitorctl"));
        const auto pin=lapilli::json::parse_strict(environment.get("EXCUBITOR_PRIVATE_OVERRIDE_PIN").value(),
                                                    {{16384,512,5}});
        const std::filesystem::path path(secrets::config_path(environment));
        require(path.is_absolute() && !path.filename().empty());
        const auto original=snapshot(local_keys::Directory(path.parent_path(),false).descriptor(),path.filename().string());
        require(!original.bytes.empty() && config.state()==secrets::ConfigState::ok && config.value().is_object());
        local_keys::Directory vault_dir(secrets::vault_dir(environment),false);
        struct stat file{};
        require(!fstatat(vault_dir.descriptor(),"vault.json",&file,AT_SYMLINK_NOFOLLOW) &&
                S_ISREG(file.st_mode) && !(file.st_mode&0077));
        const auto& token=input.at("token").get_ref<const std::string&>();
        const auto claims=private_grant(pin,token,config.value());
        const auto name=input.at("name").get<std::string>();
        const auto& value=input.at("value").get_ref<const std::string&>();
        const auto& code=request.code;
        require(principal(code) && code!="excubitor" && claims.at("service")==code && claims.at("key")==name &&
                claims.at("revision").is_number_integer() && input.at("revision").is_number_integer() &&
                claims.at("revision")==input.at("revision") && claims.at("valueSha256")==lapilli::crypto::sha256_hex(value));
        const auto& format=pin.at("allow").at(code).at(name);
        const auto service=lookup();
        require(service.at("code")==code);
        private_field(service,provided(),config.value(),name,value,format);
        actor="owner";
        site=pin.at("site").get<std::string>();
        target=code;
        key=name;
        const auto marker=lapilli::crypto::sha256_hex(claims.at("jti").get<std::string>());
        auto consume=[&] {
            require(db.all("SELECT 1 FROM audit_log WHERE action='settings.access' AND instr(payload,?1)>0 LIMIT 1",
                           {marker}).empty());
            audit("requested",marker);
        };
        auto revalidate=[&] {
            ready();
            require(snapshot(local_keys::Directory(path.parent_path(),false).descriptor(),path.filename().string())==original);
            require(lookup()==service && local_control::installed_peer(request.peer_pid,"excubitorctl"));
            secrets::MasterKeys keys(environment);
            secrets::ConfigStore fresh(environment,keys);
            require(fresh.state()==secrets::ConfigState::ok && fresh.value()==config.value() && !db.moved());
            private_field(service,provided(),fresh.value(),name,value,format);
            (void)private_grant(pin,token,fresh.value());
        };
        vault::replace_private_override(shared,code,name,pin.at("source").get<std::string>(),value,
            input.at("revision").get<long long>(),consume,revalidate);
        audit("ok");
        return {{"status",200},{"saved",true}};
    } catch (...) {
        try { audit("denied"); } catch (...) {}
        return {{"status",403},{"error","denied"}};
    }
}
}
#endif
