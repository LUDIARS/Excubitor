// Domain: federation
#include "common/local_redis.hpp"
#include "federation/cc_launch.hpp"
#include "backend/service_control.hpp"
#include <lapilli/crypto.hpp>
#include <openssl/evp.h>
#include <chrono>
#include <memory>

namespace excubitor::federation::cc_launch {
namespace {
using lapilli::Json;
using namespace std::chrono;
std::int64_t now_ms() {
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool valid_id(std::string_view s) {
    return !s.empty() && s!="." && s!=".." &&
        s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")==s.npos;
}
bool workload(std::string_view s) {
    const auto pos=s.find('/');
    return s.size()<=200 && pos!=s.npos && valid_id(s.substr(0,pos)) && valid_id(s.substr(pos+1));
}
bool fresh(const Permit& p,const Request& r,std::int64_t now) {
    return p.issued_ms>0 && p.issued_ms<=now && now<p.expires_ms && p.expires_ms-p.issued_ms<=60000 &&
           r.timestamp_ms>=now-30000 && r.timestamp_ms<=now+30000;
}

// Same canonical proof as src/federation/security/proof.ts. Only the key
// bound to the introspected workload can authenticate the supplied bytes.
bool verify(const Permit& p,const Request& r,std::string_view bearer) {
    const auto message=lapilli::json::stringify(Json::array({"excubitor-cr-v1",r.method,r.path,
        r.timestamp_ms,r.nonce,lapilli::crypto::sha256_hex(r.body),r.audience,lapilli::crypto::sha256_hex(bearer)}));
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519,nullptr,p.confirmation_key.data(),p.confirmation_key.size()),EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    return key && ctx && EVP_DigestVerifyInit(ctx.get(),nullptr,nullptr,nullptr,key.get())==1 &&
        EVP_DigestVerify(ctx.get(),r.proof.data(),r.proof.size(),
            reinterpret_cast<const unsigned char*>(message.data()),message.size())==1;
}

void audit(db::Database& db,const std::string& actor,const std::string& code,const std::string& action,
           const std::string& id,const char* state) {
    if (db.run("INSERT INTO audit_log(actor,action,target_type,target_id,payload) VALUES(?,?,'service',?,?)",
        {actor,"cc."+action,code,lapilli::json::stringify(Json{{"operation_id",id},{"state",state}})})!=1)
        throw db::SqliteError("missing audit");
}
}

Result dispatch(db::Database& db,const local_control::ClientOptions& local,const Resolve& resolve,
                const Request& r,std::string_view bearer) {
    if (!resolve || !r.https || r.method!="POST" || r.path!="/api/v1/federation/operations" ||
        r.mode!="cr-v1" || !workload(r.subject) || !workload(r.audience) || r.subject==r.audience ||
        bearer.empty() || bearer.size()>32768 || r.body.size()>65536 ||
        r.nonce.size()!=32 || r.nonce.find_first_not_of("0123456789abcdef")!=r.nonce.npos)
        return Result::denied;
    const auto body=backend::strict_control_json(r.body);
    if (!body || !body->is_object() || body->size()!=2 || !body->contains("action") ||
        !body->contains("target") || !body->at("action").is_string()) return Result::denied;
    const auto& action=body->at("action").get_ref<const std::string&>();
    const auto& target=body->at("target");
    if ((action!="start" && action!="restart") || !target.is_object() || target.size()!=2 ||
        !target.contains("kind") || target.at("kind")!="service" ||
        !target.contains("code") || !target.at("code").is_string()) return Result::denied;
    const auto& code=target.at("code").get_ref<const std::string&>();
    if (!valid_id(code) || code.size()>128 || code=="excubitor" || code=="colab-site-runner" ||
        code==local_redis::code)
        return Result::denied;
    const auto actor="cc:"+r.subject;
    const auto id="cc."+lapilli::crypto::sha256_hex(r.subject+":"+r.nonce);
    local_control::RequestInput call;
    call.target=local_control::Target::service(code);
    call.action=action;
    call.actor=actor;
    call.operation_id=id;
    std::optional<Permit> p;
    try {
        p=resolve(bearer,code,action);
        if (!p || !p->registered_peer || !p->native_target_enabled || !p->covered || !p->preflight_ok ||
            p->configured_cc!=r.subject || p->subject!=r.subject ||
            p->local_ex!=r.audience || p->audience!=r.audience ||
            p->action!="operation:"+action || p->resource!="service:"+code ||
            !fresh(*p,r,now_ms()) || !verify(*p,r,bearer)) return Result::denied;
        (void)local_control::build_request(call);
        db.exec("BEGIN IMMEDIATE");
        try {
            const auto now=now_ms();
            if (!fresh(*p,r,now)) { db.exec("ROLLBACK"); return Result::denied; }
            db.run("DELETE FROM mesh_request_nonces WHERE expires_at<=?",{now});
            if (std::get<std::int64_t>(db.all("SELECT COUNT(*) FROM mesh_request_nonces").at(0).at(0))>=100000)
                throw db::SqliteError("replay capacity");
            if (db.run("INSERT INTO mesh_request_nonces(subject,nonce,expires_at) VALUES(?,?,?) "
                       "ON CONFLICT(subject,nonce) DO NOTHING",{r.subject,r.nonce,p->expires_ms})!=1) {
                audit(db,actor,code,action,id,"replay");
                db.exec("COMMIT");
                return Result::replay;
            }
            audit(db,actor,code,action,id,"accepted");
            db.exec("COMMIT");
        } catch (...) { db.exec("ROLLBACK"); throw; }
    } catch (...) { return Result::unavailable; }

    // No retry after a lost reply. Keep the committed nonce even if execution
    // fails or the final audit cannot be written.
    auto outcome=Result::indeterminate;
    if (!fresh(*p,r,now_ms())) outcome=Result::denied;
    else try {
        auto result=backend::diagnose_service_control(id,local_control::request_local_control(call,local));
        if (result.reason=="completed") outcome=Result::completed;
        else if (result.reason=="control_failed" || result.reason=="service_disabled" ||
                 result.reason=="service_not_found") outcome=Result::failed;
    } catch (...) {}
    try {
        audit(db,actor,code,action,id,outcome==Result::completed?"completed":
            outcome==Result::denied?"expired":outcome==Result::failed?"failed":"indeterminate");
    } catch (...) { return Result::indeterminate; }
    return outcome;
}
}
