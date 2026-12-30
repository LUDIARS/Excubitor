// Domain: local-control
// @spec spec/feature/runtime-env.md
#include "supervisor/runtime_env.hpp"
#include "common/runtime_env.hpp"
#include <lapilli/crypto.hpp>
#include <portus/paseto.hpp>
#include <portus/text.hpp>
#include <chrono>
#include <map>
#include <mutex>

namespace excubitor::supervisor {
namespace {
constexpr std::int64_t max_life=300000;
void require(bool ok) {
    if (!ok) throw std::runtime_error("runtime credential denied");
}
std::int64_t timestamp(const Json& claims,const char* name) {
    return portus::parse_iso8601_ms(claims.at(name).get<std::string>()).value();
}
using Expirations=std::map<std::string,std::int64_t>;

// Nothing reusable goes into this table. The unit ledger fences the operation
// after a supervisor restart, even if the process died while spawning.
void check_once(const Expirations& presented,std::int64_t now,bool consume) {
    static std::mutex mutex;
    static Expirations spent;
    const std::lock_guard lock(mutex);
    std::erase_if(spent,[now](const auto& item){return item.second<=now;});
    require(spent.size()+presented.size()<=65536);
    for (const auto& item:presented) require(!spent.contains(item.first));
    if (consume) spent.insert(presented.begin(),presented.end());
}
}

void verify_runtime(const Json& service,const Request& request,secrets::ConfigStore& config,bool consume) {
    try {
        using namespace std::chrono;
        const auto now=duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        const auto runtime=config.service_runtime_config("excubitor").value();
        const auto& issuer=runtime.at("runtimeIssuer");
        require(!issuer.contains("purpose")); // A restricted settings issuer cannot authorize execution.
        const auto until=timestamp(issuer,"validUntil");
        require(until>now && until<=now+max_life && issuer.at("revoked").is_array());
        for (const auto& id:issuer.at("revoked")) require(id.is_string());
        const auto keys=portus::parse_paseto_key_set(portus::Json::parse(issuer.dump()));
        require(!keys.keys.empty() && keys.keys.size()==issuer.at("keys").size());
        Expirations presented;
        for (const auto& [name,policy]:service.at("ephemeral_env").items()) {
            const auto target=policy.get<std::string>();
            const auto at=target.find('/');
            require(runtime_env::injectable(name) && at!=target.npos && at>0 && at+1<target.size());
            const auto& token=request.runtime.at("env").at(name).get_ref<const std::string&>();
            portus::PasetoVerifyOptions options;
            options.now_ms=now;
            options.audience=target.substr(0,at);
            Json claims;
            for (const auto& key:keys.keys) {
                if (auto result=portus::paseto_v4_public_verify(token,key.key,options)) {
                    claims=lapilli::json::parse(result->payload.dump());
                    break;
                }
            }
            require(claims.at("kind")=="execution" && claims.at("iss")=="cernere" &&
                    claims.at("sub")==request.code && claims.at("scope")==Json::array({target.substr(at+1)}) &&
                    claims.at("operation")==request.operation_id && claims.at("run")==request.runtime.at("run") &&
                    claims.at("step")==request.runtime.at("step"));
            const auto issued=timestamp(claims,"iat"), expires=timestamp(claims,"exp");
            require(issued>0 && issued<=now && now<expires && expires-issued<=max_life &&
                    (!claims.contains("nbf") || timestamp(claims,"nbf")<=now));
            const auto id=claims.at("jti").get<std::string>();
            require(!id.empty() && id.size()<=256);
            for (const auto& denied:issuer.at("revoked")) require(denied!=id);
            require(presented.emplace(lapilli::crypto::sha256_hex(id),expires).second);
        }
        check_once(presented,now,consume);
    } catch (...) {
        // Parsing or signature errors must never quote the input.
        throw std::runtime_error("runtime credential denied");
    }
}
}
