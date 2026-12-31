// Domain: local-control
// Outbound cr-v1 only. No caller-selected endpoint, grant or alternate auth mode.
#include "supervisor/vault_peer.hpp"
#ifdef __linux__
#include "secrets/encrypted_blob.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/url.hpp>
#include <openssl/pem.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <set>

namespace excubitor::supervisor {
namespace {
using lapilli::Json;
using namespace std::chrono;
using vault::Verdict;
namespace http=lapilli::http;
namespace crypto=lapilli::crypto;

void require(bool ok) {
    if (!ok) throw std::runtime_error("vault_peer_invalid");
}
bool safe(const std::string& value) {
    return !value.empty() && std::all_of(value.begin(),value.end(),[](unsigned char c){return c>=33 && c<=126;});
}
void exact(const Json& o,std::initializer_list<std::string_view> keys) {
    require(o.is_object() && o.size()==keys.size());
    for (auto k:keys) require(o.contains(std::string(k)));
}
std::string read_file(const std::string& path,bool key=false) {
    require(!path.empty() && path.find('\0')==path.npos && (!key || path.front()=='/'));
    struct File {int fd; ~File(){if(fd>=0) ::close(fd);}};
    File f{open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
    struct stat st{};
    require(f.fd>=0 && !fstat(f.fd,&st) && S_ISREG(st.st_mode) && st.st_size>0 &&
            st.st_size<=1048576 && (st.st_uid==geteuid() || (!key && st.st_uid==0)) &&
            !(st.st_mode&(key?0077:0022)));
    std::string out;
    char block[8192];
    while (auto n=::read(f.fd,block,sizeof(block))) {
        require(n>0 && out.size()+n<=1048576);
        out.append(block,static_cast<size_t>(n));
    }
    return out;
}
std::string endpoint(const std::string& value) {
    const auto u=lapilli::url::parse(value);
    require(safe(value) && value.starts_with("https://") && value.find_first_of("@?#\\")==value.npos &&
            u && u->protocol=="https:" && !u->hostname.empty() && u->username.empty() && u->password.empty() &&
            u->search.empty() && u->hash.empty() && u->effective_port()!=0);
    return value;
}
std::string workload(const std::string& s) {
    auto i=s.find('/');
    require(s.size()<=200 && i!=s.npos && i>0 && i+1<s.size() && s.find('/',i+1)==s.npos &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/")==s.npos);
    return s;
}
std::string setting(const env::Reader& env,const std::string& key) {
    require(!key.empty() && key[0]>='A' && key[0]<='Z' &&
            key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")==key.npos);
    auto v=env.get(key);
    require(v && !v->empty() && v->find('\0')==v->npos);
    return *v;
}
struct Binding {
    std::string local,remote,issuer,base,id,secret,pem,cfid,cfsecret;
    bool operator==(const Binding&) const = default;
};

std::optional<Binding> bind_peer(db::Database& db,const env::Reader& env,secrets::MasterKeys& keys,
                                 const std::string& id) {
    auto rows=db.all("SELECT base_url,cf_access_id,cf_access_secret FROM remote_peers WHERE id=? AND enabled=1",{id});
    const auto path=env.get("EXCUBITOR_MESH_SECURITY_FILE");
    if (rows.size()!=1 || !path || path->empty()) return {};
    const auto config=Json::parse(read_file(*path));
    const auto& peers=config.at("peers");
    if (!peers.is_object() || !peers.contains(id) || peers.at(id).value("mode","")!="cr-v1") return {};
    const auto& local=config.at("local");
    const auto& authority=config.at("authority");
    require(config.at("version")==1 && config.size()==4+config.count("concordia")+config.count("artifacts"));
    if (config.contains("concordia")) {
        exact(config.at("concordia"),{"audience"});
        require(workload(config.at("concordia").at("audience").get<std::string>()).ends_with("/concordia"));
    }
    if (config.contains("artifacts")) {
        require(config.at("artifacts").is_object());
        for (const auto& hash:config.at("artifacts")) {
            auto s=hash.get<std::string>();
            require(s.size()==64 && s.find_first_not_of("0123456789abcdef")==s.npos);
        }
    }
    exact(authority,{"tokenUrl","introspectionUrl"});
    if (local.contains("privateKeyEnv")) exact(local,{"subject","clientIdEnv","clientSecretEnv","privateKeyEnv"});
    else exact(local,{"subject","clientIdEnv","clientSecretEnv","privateKeyFile"});
    Binding b;
    b.local=workload(local.at("subject").get<std::string>());
    std::set<std::string> subjects{b.local};
    for (const auto& peer:peers) {
        if (peer.at("mode")=="cr-v1") {
            exact(peer,{"mode","subject","audience"});
            const auto who=workload(peer.at("subject").get<std::string>());
            require(subjects.insert(who).second && peer.at("audience")==who);
        } else {
            exact(peer,{"mode"});
            require(peer.at("mode")=="disabled" || peer.at("mode")=="legacy-monitor");
        }
    }
    b.remote=peers.at(id).at("audience").get<std::string>();
    b.issuer=endpoint(authority.at("tokenUrl").get<std::string>());
    endpoint(authority.at("introspectionUrl").get<std::string>());
    b.base=endpoint(std::get<std::string>(rows[0][0]));
    require(lapilli::url::parse(b.base)->pathname=="/");
    if (b.base.ends_with('/')) b.base.pop_back();
    b.id=setting(env,local.at("clientIdEnv").get<std::string>());
    b.secret=setting(env,local.at("clientSecretEnv").get<std::string>());
    b.pem=local.contains("privateKeyEnv") ? setting(env,local.at("privateKeyEnv").get<std::string>())
                                         : read_file(local.at("privateKeyFile").get<std::string>(),true);
    b.cfid=db::as_text(rows[0][1]).value_or("");
    const auto stored=db::as_text(rows[0][2]).value_or("");
    if (!stored.empty() || !b.cfid.empty()) {
        require(safe(b.cfid) && !stored.empty());
        const auto blob=Json::parse(stored);
        require(secrets::is_encrypted_blob(blob));
        auto v=secrets::open_encrypted_blob(blob,keys.current());
        for (const auto& old:keys.legacy()) {
            if (v) break;
            v=secrets::open_encrypted_blob(blob,old);
        }
        require(v && v->is_string());
        b.cfsecret=v->get<std::string>();
        require(safe(b.cfsecret));
    }
    return b;
}

struct Answer { Verdict verdict; Json body; };
Answer post(http::ClientRequest& req,bool peer) {
    req.method="POST";
    req.redirect=http::RedirectMode::error;
    req.timeout=req.connect_timeout=peer ? 10s : 5s;
    req.max_body=peer ? (4u<<20) : (128u<<10);
    req.headers.emplace_back("content-type","application/json");
    req.headers.emplace_back("accept","application/json");
    int status=0;
    req.on_head=[&](const auto& response){status=response.status;};
    http::FetchFailure error;
    const auto response=http::try_fetch(req,&error);
    if (response) status=response->status;
    if (status==401 || status==403) return {Verdict::revoked,{}};
    if (peer && status==404 && response) return {Verdict::unbound,{}};
    using K=http::FetchErrorKind;
    if ((status>=500 && status<=599) || status==408 || status==429 ||
        (!status && !response && (error.kind==K::timeout || error.kind==K::connect || error.kind==K::dns)))
        return {Verdict::outage,{}};
    if (!response || status<200 || status>=300) return {Verdict::invalid,{}};
    return {Verdict::approved,Json::parse(response->body)};
}

std::string sign(EVP_PKEY* key,const std::string& message) {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    std::string sig(64,'\0');
    size_t n=sig.size();
    require(ctx && EVP_DigestSignInit(ctx.get(),nullptr,nullptr,nullptr,key)==1 &&
        EVP_DigestSign(ctx.get(),reinterpret_cast<unsigned char*>(sig.data()),&n,
            reinterpret_cast<const unsigned char*>(message.data()),message.size())==1 && n==sig.size());
    return crypto::base64url_encode(sig);
}
} // namespace

vault::PeerReply fetch_peer_env(db::Database& db,const env::Reader& env,secrets::MasterKeys& keys,
                                const std::string& id,const std::string& code) {
    try {
        require(!code.empty() && code.size()<=128 && safe(code));
        const auto binding=bind_peer(db,env,keys,id);
        if (!binding) return {Verdict::revoked,{}};
        const auto& b=*binding;
        std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(b.pem.data(),static_cast<int>(b.pem.size())),BIO_free);
        require(bio!=nullptr);
        auto no_prompt=[](char*,int,int,void*)->int{return 0;};
        std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(
            PEM_read_bio_PrivateKey(bio.get(),nullptr,no_prompt,nullptr),EVP_PKEY_free);
        require(key && EVP_PKEY_is_a(key.get(),"ED25519"));
        http::ClientRequest issue;
        issue.url=b.issuer;
        issue.body=Json{{"audience",b.remote},{"action","vault"},{"resource","service:"+code},
                        {"client_id",b.id},{"client_secret",b.secret}}.dump();
        auto result=post(issue,false);
        if (result.verdict==Verdict::revoked) return {Verdict::revoked,{}};
        if (bind_peer(db,env,keys,id)!=binding) return {Verdict::revoked,{}};
        if (result.verdict!=Verdict::approved) return {result.verdict,{}};
        exact(result.body,{"access_token"});
        auto token=result.body.at("access_token").get<std::string>();
        require(token.size()<=32768 && safe(token));
        const std::string path="/api/v1/federation/vault/env";
        http::ClientRequest call;
        call.url=b.base+path;
        call.body=Json{{"service",code}}.dump();
        const auto now=duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        const auto nonce=crypto::random_hex(16);
        const auto message=Json::array({"excubitor-cr-v1","POST",path,now,nonce,crypto::sha256_hex(call.body),
                                        b.remote,crypto::sha256_hex(token)}).dump();
        call.headers={{"authorization","Bearer "+token},{"x-excubitor-auth","cr-v1"},
          {"x-excubitor-workload",b.local},{"x-excubitor-audience",b.remote},{"x-excubitor-ts",std::to_string(now)},
          {"x-excubitor-nonce",nonce},{"x-excubitor-signature",sign(key.get(),message)}};
        if (!b.cfid.empty()) {
            call.headers.emplace_back("CF-Access-Client-Id",b.cfid);
            call.headers.emplace_back("CF-Access-Client-Secret",b.cfsecret);
        }
        auto value=post(call,true);
        if (value.verdict==Verdict::revoked) return {Verdict::revoked,{}};
        if (bind_peer(db,env,keys,id)!=binding) return {Verdict::revoked,{}};
        return {value.verdict,std::move(value.body)};
    } catch (...) { return {}; } // never log policy, endpoints, credentials or replies
}
}
#else
namespace excubitor::supervisor {
vault::PeerReply fetch_peer_env(db::Database&,const env::Reader&,secrets::MasterKeys&,
                                const std::string&,const std::string&) { return {}; }
}
#endif
