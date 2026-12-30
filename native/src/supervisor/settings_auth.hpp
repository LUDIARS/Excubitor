// Domain: local-control
#pragma once
#ifdef __linux__
#include "supervisor/request.hpp"
#include "secrets/config_store.hpp"
#include <lapilli/crypto.hpp>
#include <portus/paseto.hpp>
#include <portus/text.hpp>
#include <chrono>
#include <algorithm>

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

inline Json verify(const Json& issuer,const std::string& token) {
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

inline constexpr const char* approval="authorize-concordia-mode";
inline constexpr const char* binding="bind-concordia-mode";

// A deployment pin is a prerequisite, never learned from the caller, HTTP or the Vault.
inline Json anchor(const env::Reader& environment) {
    auto pin=lapilli::json::parse(environment.get("EXCUBITOR_CONCORDIA_POLICY_PIN").value(),{1024,16,3});
    auto site=pin.at("site").get<std::string>();
    auto kid=pin.at("kid").get<std::string>();
    require(pin.size()==3 && !site.empty() && site.size()<=96 &&
        site.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==site.npos &&
        !kid.empty() && kid.size()<=128 && pin.at("public_key").is_string());
    return pin;
}
inline Json pinned_keys(const Json& pin) {
    return Json::array({Json{{"kid",pin.at("kid")},{"public_key",pin.at("public_key")}}});
}
inline void check_key(const Json& issuer,const Json& pin) {
    const auto& list=issuer.at("keys");
    require(list.is_array() && list.size()==1 && list[0].size()==2 &&
            list[0].at("kid")==pin.at("kid") && list[0].at("public_key")==pin.at("public_key"));
    auto parsed=portus::parse_paseto_key_set(portus::Json::parse(issuer.dump()));
    require(parsed.keys.size()==1 && lapilli::crypto::base64_encode(parsed.keys.front().key)==pin.at("public_key").get<std::string>());
}
inline void bound(const Json& claims,const Json& pin,const char* action) {
    require(claims.at("service")=="concordia" && claims.at("site")==pin.at("site") &&
            claims.at("sub")=="owner" && claims.at("scope")==Json::array({"vault:manage"}) &&
            claims.at("action")==action && claims.at("key")=="CONCORDIA_MODE" &&
            claims.at("valueSha256")==lapilli::crypto::sha256_hex("org") &&
            claims.at("kid")==pin.at("kid"));
}
inline Json authorization(const env::Reader& environment,const std::string& token) {
    const auto pin=anchor(environment);
    portus::PasetoVerifyOptions options;
    options.audience="excubitor";
    options.now_ms=now();
    const auto keys=portus::parse_paseto_key_set(portus::Json::parse(Json{{"keys",pinned_keys(pin)}}.dump()));
    require(keys.keys.size()==1);
    auto signed_grant=portus::paseto_v4_public_verify(token,keys.keys.front().key,options).value();
    const auto snapshot=lapilli::json::parse(signed_grant.payload.dump()).at("runtimeIssuer");
    check_key(snapshot,pin);
    auto claims=verify(snapshot,token);
    bound(claims,pin,approval);
    require(snapshot.size()==3 && date(snapshot,"validUntil")<=date(claims,"exp") &&
            snapshot.at("revoked").size()<=128);
    for (auto& id:snapshot.at("revoked")) {
        const auto& text=id.get_ref<const std::string&>();
        require(!text.empty() && text.size()<=128);
    }
    return claims;
}
inline Json authenticate(secrets::ConfigStore& config,const std::string& token,const env::Reader& environment) {
    const auto issuer=config.service_runtime_config("excubitor").value().at("runtimeIssuer");
    auto claims=verify(issuer,token);
    require(claims.value("action","")!=approval && !claims.contains("runtimeIssuer"));
    if (issuer.contains("purpose")) {
        const auto pin=anchor(environment);
        require(issuer.at("purpose")==binding);
        check_key(issuer,pin);
        bound(claims,pin,binding);
    }
    return claims;
}
}
#endif
