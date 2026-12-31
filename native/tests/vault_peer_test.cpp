// Domain: secrets
#include "support/test_support.hpp"
#include "vault/vault_inject.hpp"
#include "vault/settings.hpp"
#include "secrets/cipher.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>
#include <fstream>

using namespace excubitor;
using namespace excubitor::vault;
namespace crypto = lapilli::crypto;

LAPILLI_TEST("authorized peer, local override, restart, revocation and crash fence") {
    test::TempDir dir;
    const auto key=crypto::random_bytes(32);
    auto data=DataKey::with_key(key);
    const auto iv=crypto::random_bytes(12);
    std::string tag;
    auto ct=secrets::aes_256_gcm_seal(key,iv,"SITE","local",tag);
    Json entry={{"iv",crypto::base64_encode(iv)},{"ct",crypto::base64_encode(ct)},{"tag",crypto::base64_encode(tag)}};
    Json doc={{"version",1},{"source_peer_id","fixture"},{"overrides",{{"demo",{"SITE"}}}},
              {"entries",{{"SITE",{{"sealed",entry},{"updated_at",1}}}}}};
    dir.write("vault.json",doc.dump());
    auto read=[&] { return Json::parse(std::ifstream(dir.file("vault.json"))); };
    PeerReply ok{Verdict::approved,{{"env",{{"SITE","primary"},{"SECOND","second"}}}}};
    PeerReply reply=ok;
    std::string event;
    PeerSource source{
        [&](const std::string& peer,const std::string& code){
            if(peer!="fixture" || code!="demo") throw std::runtime_error("unexpected source");
            return reply;
        },
        [&](const char* s,const std::string&,std::int64_t){event=s;}
    };
    auto resolve=[&](bool fallback=true) {
        Vault v(dir.str(),data);
        return resolve_vault_env("demo",v,&source,fallback);
    };
    auto refused=[&](bool fallback=true) {
        try { resolve(fallback); } catch(const std::runtime_error&) {return true;}
        return false;
    };
    reply.body["env"]["RELAY_TOKEN"]="never-cache";
    LAPILLI_CHECK(refused() && !read().contains("cache"));
    reply=ok;
    auto env=resolve();
    LAPILLI_CHECK(env.at("SITE")=="local" && env.at("SECOND")=="second");
    auto cached=read().at("cache").at("demo");
    LAPILLI_CHECK(open_value(key,"cache:demo:SITE",cached.at("env").at("SITE"))=="primary");
    LAPILLI_CHECK(cached.at("visibility").at("SECOND")=="secret");
    reply.body["missing"]={"UNSET"};
    LAPILLI_CHECK(refused());
    reply.body["missing"]={"SITE"};
    LAPILLI_CHECK(resolve()==env);
    reply.body["env"]=nullptr;
    LAPILLI_CHECK(refused());
    reply={Verdict::outage,{}};
    LAPILLI_CHECK(resolve()==env && event=="cache-used");
    dir.write(".vault-pending-"+crypto::sha256_hex("demo"),"");
    LAPILLI_CHECK(refused());
    reply=ok;
    LAPILLI_CHECK(resolve()==env);
    reply={Verdict::revoked,{}};
    LAPILLI_CHECK(refused() && event=="cache-discarded");
    LAPILLI_CHECK(!read().at("cache").contains("demo"));
    reply={Verdict::outage,{}};
    LAPILLI_CHECK(refused());
    reply=ok;
    LAPILLI_CHECK(resolve(false)==env && !read().at("cache").contains("demo"));
    LAPILLI_CHECK(resolve()==env);
    reply={Verdict::outage,{}};
    LAPILLI_CHECK(refused(false) && event=="fallback-disabled");
    LAPILLI_CHECK(!read().at("cache").contains("demo"));
    reply={Verdict::unbound,{}};
    LAPILLI_CHECK(resolve().size()==1 && resolve().at("SITE")=="local");
    doc["overrides"]["demo"]={"UNSET"};
    dir.write("vault.json",doc.dump());
    LAPILLI_CHECK(refused());
}

LAPILLI_TEST("initial parent binding rejects a stale Vault and preserves the concurrent change") {
    test::TempDir dir;
    dir.write("vault.key",crypto::base64_encode(crypto::random_bytes(32)));
    std::filesystem::permissions(dir.file("vault.key"),std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    dir.write("vault.json",R"({"version":1,"source_peer_id":"fixture"})");
    Vault vault(dir.str());
    int checked=0;
    bool denied=false;
    try {
        bind_concordia_mode(vault,[&] {
            if (++checked==2) dir.write("vault.json",R"({"version":1,"source_peer_id":"changed"})");
        });
    } catch (const std::runtime_error&) { denied=true; }
    LAPILLI_CHECK(checked==2 && denied);
    const auto after=Json::parse(std::ifstream(dir.file("vault.json")));
    LAPILLI_CHECK(after.at("source_peer_id")=="changed" && !after.contains("bindings") && !after.contains("entries"));
}
