// Domain: edge-access
#pragma once
#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace excubitor::edge {
// Offline contract for the review gate only. A visitor is an audit label,
// never an administrator, a service grant or a replacement for Access.
struct Visitor { std::string id,encoded_name; };
struct ReviewPolicy {
    std::string_view secret;
    std::int64_t ttl_seconds=43200;
};
inline bool login_origin(std::string_view trusted,std::string_view supplied) {
    return trusted.starts_with("https://") && trusted.size()>8 &&
        trusted.substr(8).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-")==trusted.npos &&
        supplied==trusted;
}
inline std::optional<Visitor> verify_review(const ReviewPolicy& policy,std::string_view value,
                                             std::int64_t now) {
    using namespace lapilli;
    constexpr std::int64_t max_safe=9007199254740991LL;
    if (policy.secret.size()<32 || policy.ttl_seconds<1 || policy.ttl_seconds>max_safe ||
        now<0 || now>max_safe || value.size()>4096) return {};
    const auto dot=value.find('.');
    if (dot==0 || dot==value.npos || value.size()-dot!=44) return {};
    try {
        const auto body=value.substr(0,dot);
        const auto signature=crypto::base64url_encode(crypto::hmac_sha256(policy.secret,body));
        if (!crypto::constant_time_equal(value.substr(dot+1),signature)) return {};
        const auto decoded=crypto::base64url_decode(body);
        if (!decoded || !text::is_valid_utf8(*decoded) || crypto::base64url_encode(*decoded)!=body) return {};
        const auto data=json::parse(*decoded,{4096,16,2});
        if (!data.is_object() || data.size()!=4) return {};
        const auto& id=data.at("id").get_ref<const std::string&>();
        const auto& name=data.at("name").get_ref<const std::string&>();
        if (id.empty() || id.size()>128 ||
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=id.npos ||
            text::js_trim(name).empty() ||
            std::count_if(name.begin(),name.end(),[](unsigned char c){return (c&0xc0)!=0x80;})>40) return {};
        for (const char* key:{"iat","exp"}) {
            const auto& field=data.at(key);
            if (!field.is_number_integer() || field<0 || field>max_safe) return {};
        }
        const auto issued=data.at("iat").get<std::int64_t>();
        const auto expires=data.at("exp").get<std::int64_t>();
        if (issued>now || expires<=now || expires-issued>policy.ttl_seconds) return {};
        return Visitor{id,url::encode_uri_component(name)};
    } catch (...) {return {};}
}

// No network access or forwarding capability. Return a header plan only for
// one verified review cookie; do not reuse a caller-supplied visitor label.
using ReviewHeaders=std::vector<std::pair<std::string,std::string>>;
inline std::optional<ReviewHeaders> review_headers(const ReviewPolicy& policy,
                                                    const ReviewHeaders& incoming,std::int64_t now) {
    ReviewHeaders output;
    std::optional<Visitor> visitor;
    std::string retained;
    for (const auto& [name,value]:incoming) {
        const auto key=lapilli::text::ascii_lower(name);
        if (key.empty() || key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")!=key.npos ||
            value.find_first_of("\r\n\0",0,3)!=value.npos) return {};
        if (key=="x-gate-visitor-id" || key=="x-gate-visitor-name") continue;
        if (key!="cookie") {
            output.emplace_back(name,value);
            continue;
        }
        std::string_view rest(value);
        while (!rest.empty()) {
            const auto end=rest.find(';');
            const auto token=lapilli::text::js_trim(rest.substr(0,end));
            if (!token.empty()) {
                const auto eq=token.find('=');
                if (eq==0 || eq==token.npos) return {};
                const auto cookie_name=token.substr(0,eq);
                if (lapilli::text::js_trim(cookie_name)!=cookie_name) return {};
                if (cookie_name=="pg_session") {
                    if (visitor) return {};
                    visitor=verify_review(policy,std::string_view(token).substr(eq+1),now);
                    if (!visitor) return {};
                } else {
                    if (!retained.empty()) retained+="; ";
                    retained+=token;
                }
            }
            if (end==rest.npos) break;
            rest.remove_prefix(end+1);
        }
    }
    if (!visitor) return {};
    if (!retained.empty()) output.emplace_back("Cookie",retained);
    output.emplace_back("X-Gate-Visitor-Id",visitor->id);
    output.emplace_back("X-Gate-Visitor-Name",visitor->encoded_name);
    return output;
}
} // namespace excubitor::edge
