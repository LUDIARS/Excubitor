// Domain: http-api
#include "backend/access_http.hpp"
#include "backend/health_cache.hpp"
#include "backend/browser_guard.hpp"
#include "backend/series_read.hpp"
#include <lapilli/text.hpp>
#include <lapilli/crypto.hpp>
#include <lapilli/url.hpp>
#include <boost/asio/ip/address.hpp>
#include <map>
#include <set>

namespace excubitor::backend {
namespace {
using lapilli::Json;
namespace http = lapilli::http;
using Sites = std::map<std::string, std::set<std::string>>;

// Non-public entries remain subject to the downstream browser guard.
bool public_host(const std::string& host) {
    if (host == "localhost" || host.ends_with(".ts.net")) return false;
    boost::system::error_code ec;
    const auto ip = boost::asio::ip::make_address(host, ec);
    if (ec) return true;
    if (ip.is_loopback()) return false;
    if (ip.is_v6()) {
        const auto bytes = ip.to_v6().to_bytes();
        return (bytes[0] & 0xfe) != 0xfc && !ip.to_v6().is_link_local();
    }
    const auto b = ip.to_v4().to_bytes();
    return !(b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
             (b[0] == 192 && b[1] == 168) || (b[0] == 100 && b[1] >= 64 && b[1] <= 127) ||
             (b[0] == 169 && b[1] == 254));
}

Sites public_sites(std::string_view input) {
    Sites result;
    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto entry = lapilli::text::js_trim(input.substr(0, comma));
        input = comma == input.npos ? std::string_view{} : input.substr(comma+1);
        auto url = lapilli::url::parse(entry);
        if (!url || (url->protocol != "https:" && url->protocol != "http:") ||
            !url->username.empty() || !url->password.empty() || !url->search.empty() ||
            !url->hash.empty() || url->pathname != "/" || entry.find('*') != entry.npos ||
            !public_host(url->bare_hostname())) continue;
        result[url->host()].insert(url->origin());
    }
    return result;
}

Json fetch_keys(const std::string& issuer, const KeyTransport& transport) {
    http::ClientRequest req;
    req.url = issuer + "/cdn-cgi/access/certs";
    req.redirect = http::RedirectMode::error;
    req.address_policy = http::AddressPolicy::public_only;
    req.connect_timeout = req.timeout = std::chrono::seconds(5);
    req.max_body = 256 * 1024;
    const auto response = transport(req);
    if (!response.ok() || response.redirected || response.body.size() > req.max_body) return nullptr;
    return response.json({req.max_body, 8192, 16});
}

LocalResponse reject(int code, const char* reason) {
    LocalResponse r;
    r.status = code;
    r.body = std::string(R"({"error":")") + reason + R"("})";
    return r;
}
using VerifiedRead = std::function<LocalResponse(const LocalRequest&,const AccessIdentity&,std::string_view)>;

AccessGuard make_guard(std::string_view origins, RuntimeReader runtime,
                                KeyTransport transport, AccessClock clock, VerifiedRead read) {
    auto sites = public_sites(origins);
    if (origins.empty()) return {};
    Json config;
    AccessKeys keys;
    try {
        const auto settings = sites.empty() ? Json::object() : runtime();
        const auto it = settings.find("cloudflareAccess");
        if (it != settings.end()) {
            if (auto issuer = access_issuer(*it)) {
                config = Json{{"teamDomain",it->at("teamDomain")},{"audience",it->at("audience")}};
                keys = cached_access_keys(*issuer, [base=*issuer, transport=std::move(transport)] {
                    return fetch_keys(base,transport);
                }, std::move(clock));
            }
        }
    } catch (...) {
        keys = {};
    }
    return [sites=std::move(sites), config=std::move(config), keys=std::move(keys), read=std::move(read)]
           (const LocalRequest& r, std::string_view assertion) -> std::optional<LocalResponse> {
        if (!r.host || r.ambiguous) return reject(403,"invalid_host");
        auto host = *r.host;
        for (char& c : host) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a'-'A'));
        auto site = sites.find(host);
        if (site == sites.end()) {
            if (read) return reject(403,"invalid_host");
            const auto url = lapilli::url::parse("http://" + host);
            if (!url || url->host() != host || public_host(url->bare_hostname()))
                return reject(403,"invalid_host");
            return std::nullopt; // the private-network and local policies remain upstream
        }
        if (!keys) return reject(403,"invalid_host");
        if (r.origin && !site->second.contains(*r.origin))
            return reject(403,visibility_path(r.path) ? "local_origin_required" : "invalid_origin");
        if (r.fetch_site && !r.fetch_site->empty() && *r.fetch_site != "same-origin" && *r.fetch_site != "none")
            return reject(403,"cross_site_request");
        const auto result = verify_access(assertion,config,keys);
        const auto* identity = std::get_if<AccessIdentity>(&result);
        if (!identity)
            return reject(401,"access_required");
        if (r.method != "GET" && r.method != "HEAD" && r.method != "OPTIONS" && r.has_body && !r.json_media)
            return reject(415,"json_required");
        if (read) return read(r,*identity,lapilli::crypto::sha256_hex(assertion));
        return std::nullopt;
    };
}
} // namespace

AccessGuard public_access_guard(std::string_view origins, RuntimeReader runtime,
                                KeyTransport transport, AccessClock clock) {
    return make_guard(origins,std::move(runtime),std::move(transport),std::move(clock),{});
}

#ifdef EXCUBITOR_ISOLATED_PORT_READS
RelayOptions isolated_admin_lists(std::string origin, RuntimeReader admin, KeyTransport transport,
                                  std::shared_ptr<const process::PortReportCache> ports,
                                  ListRestriction allowed, AccessClock clock) {
    const auto sites = public_sites(origin);
    if (!origin.starts_with("https://") || sites.size()!=1 || !sites.begin()->second.contains(origin) ||
        !ports || !admin || !transport || !allowed || !clock) throw std::invalid_argument("invalid isolated admin reader");
    RelayOptions options;
    // No unauthenticated loopback handler, node relay or control path.
    options.local = [](const LocalRequest& r) -> std::optional<LocalResponse> {
        if (!guarded_path(r.path)) return reject(403,"denied");
        return std::nullopt;
    };
    options.access_guard = make_guard(origin,std::move(admin),std::move(transport),std::move(clock),
        [ports=std::move(ports),allowed=std::move(allowed)](
            const LocalRequest& r,const AccessIdentity& who,std::string_view id) {
            if (r.method!="GET" || r.has_body || r.target!=r.path ||
                (r.target!="/api/v1/services" && r.target!="/api/v1/ports") ||
                who.source==AccessIdentity::Source::none || !who.subject || who.subject->empty())
                return reject(403,"denied");
            // Never attach a grant to a snapshot. Recheck before returning
            // either a cached body or the state of the observation source.
            try {
                if (!allowed(who,id,r.target)) return reject(403,"denied");
                auto result = observed_list(*ports,r.target);
                if (!allowed(who,id,r.target)) return reject(403,"denied");
                return result;
            } catch (...) {
                return reject(403,"denied");
            }
        });
    return options;
}
#endif

RelayOptions isolated_liveness_reader(std::string origin, RuntimeReader runtime,
                                      KeyTransport transport, std::string database,
                                      LivenessGrant grant) {
    const auto sites = public_sites(origin);
    if (!origin.starts_with("https://") || sites.size()!=1 || !sites.begin()->second.contains(origin) ||
        database.empty() || !transport || grant.service.empty() ||
        grant.service.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        throw std::invalid_argument("invalid isolated reader configuration");
    RelayOptions options;
    // No loopback exemption, local data handler, control handler or proxy.
    options.local = [](const LocalRequest& r) -> std::optional<LocalResponse> {
        if (!guarded_path(r.path)) return reject(403,"denied");
        return std::nullopt;
    };
    options.access_guard = make_guard(origin,std::move(runtime),std::move(transport),std::chrono::steady_clock::now,
        [grant=std::move(grant),database=std::move(database)](const LocalRequest& r,const AccessIdentity& who,std::string_view) {
            if (who.source==AccessIdentity::Source::none || !who.subject) return reject(403,"denied");
            const auto& allowed = who.source==AccessIdentity::Source::email ? grant.email : grant.subject;
            if (allowed.empty() || who.subject != allowed || (r.method!="GET" && r.method!="HEAD") ||
                r.has_body || r.path!="/api/v1/services/"+grant.service+"/liveness")
                return reject(403,"denied");
            if (r.target!=r.path) {
                const auto prefix = r.path+"?window_min=";
                if (!r.target.starts_with(prefix)) return reject(403,"denied");
                auto digits = std::string_view(r.target).substr(prefix.size());
                if (digits.empty() || digits.size()>4 || digits.find_first_not_of("0123456789")!=digits.npos)
                    return reject(403,"denied");
            }
            return series_read(r,database).value_or(reject(403,"denied"));
        });
    return options;
}
} // namespace excubitor::backend
