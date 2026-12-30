// Domain: test-environment
// Runs in a private XDG_RUNTIME_DIR created by sfpc_package.py. Only this process
// has the throwaway authority and caller. The other end is the packaged backend.
#include "support/service_caller.hpp"
#include "secrets/encrypted_blob.hpp"
#include "secrets/cipher.hpp"

#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace {
void signal_stage(const char* stage) {
    lapilli::fs::write_file(stage, "ready", true);
}

void wait_for_backend(const char* stage, const test::FakeAuthority& authority) {
    eventually([&] { return std::filesystem::exists(stage); });
    const Json describe = Json::object({{"ctx", Asked().context()}, {"service", "excubitor"}});
    eventually([&] {
        const Caller client("concordia", "excubitor", authority);
        const auto frame = client.send(chain::kDescribe, describe)->next();
        return frame.note.empty() && frame.body.at("data").at("declRev").as_string() == chain::capabilities_revision();
    });
}

void setup_vault() {
    namespace crypto=lapilli::crypto;
    const auto key=crypto::random_bytes(32);
    lapilli::fs::write_file("vault/vault.key",crypto::base64_encode(key),true);
    std::filesystem::permissions("vault/vault.key",std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    lapilli::Json doc={{"version",1},{"bindings",{
        {"injected",{"DB_URL","CERT_DATA","RELAY_TOKEN"}},
        {"cernere",{"CERNERE_PASETO_SECRET_KEY","CERNERE_SECRET_KEY","DATABASE_URL","WEBAUTHN_RP_ID","WEBAUTHN_ORIGINS","LISTEN_PORT"}}}}};
    for (const auto* name:{"DB_URL","CERT_DATA","RELAY_TOKEN","CERNERE_PASETO_SECRET_KEY","CERNERE_SECRET_KEY","DATABASE_URL","WEBAUTHN_RP_ID","WEBAUTHN_ORIGINS","LISTEN_PORT"}) {
        const auto iv=crypto::random_bytes(12);
        std::string tag;
        const auto ct=secrets::aes_256_gcm_seal(key,iv,name,std::string("vault-canary-")+name,tag);
        doc["entries"][name]={{"sealed",{{"iv",crypto::base64_encode(iv)},{"ct",crypto::base64_encode(ct)},
                              {"tag",crypto::base64_encode(tag)}}},{"updated_at",1}};
    }
    lapilli::fs::write_file("vault/vault.json",doc.dump(),true);
}
Asked action_for(std::string id,std::string code,std::string action="start") {
    Asked request;
    request.action=action;
    request.args.set("code",code);
    request.chain=request.kick=request.idem=id;
    return request;
}
Json injected(const Asked& request,const test::FakeAuthority& authority,std::string mode) {
    auto input=request.execute();
    const auto token=authority.credential("injected","relay",[&](Json& claims) {
        claims.set("iss","cernere");
        claims.set("kind","execution");
        claims.set("run","run-1");
        claims.set("step","start");
        claims.set("operation","chain-"+lapilli::crypto::sha256_hex("concordia\n"+request.chain+"\n1.1"));
        claims.set("scope",Json::array({"relay:invoke"}));
        claims.set("exp",portus::iso_time(now_ms()+60000));
        if (mode=="revoked") claims.set("jti","withdrawn");
        if (mode=="expired") claims.set("exp",portus::iso_time(now_ms()-1000));
        if (mode=="ttl") claims.set("exp",portus::iso_time(now_ms()+600000));
        if (mode=="scope") claims.set("scope",Json::array({"relay:admin"}));
        if (mode=="sub" || mode=="aud" || mode=="run" || mode=="step" || mode=="operation") claims.set(mode,"other");
    });
    auto env=Json::object({{"DB_URL","cc-runtime-canary"},{"CERT_DATA"," "}});
    if (mode!="missing") env.set("RELAY_TOKEN",mode=="signature" ? token+"x" : token);
    if (mode=="unknown") env.set("LD_PRELOAD","unexpected");
    input.set("runtimeEnv",env);
    return input;
}
void runtime_checks(const Caller& caller,const test::FakeAuthority& authority) {
    for (const std::string mode : {"missing","expired","ttl","scope","sub","aud","run","step","operation","revoked","signature","unknown"}) {
        const auto request=action_for("deny-"+mode,"injected");
        const auto result=caller.send(chain::kExecute,injected(request,authority,mode))->last();
        LAPILLI_CHECK_EQ(status_of(result),std::string("failed"));
    }
    auto cr_override=action_for("cr-override","cernere").execute();
    cr_override.set("runtimeEnv",Json::object({{"CERNERE_PASETO_SECRET_KEY","cc-runtime-canary"}}));
    LAPILLI_CHECK_EQ(status_of(caller.send(chain::kExecute,cr_override)->last()),std::string("failed"));
    const auto cr=action_for("vault-only","cernere").execute();
    LAPILLI_CHECK_EQ(status_of(caller.send(chain::kExecute,cr)->last()),std::string("succeeded"));
    const auto request=action_for("runtime-ok","injected");
    const auto input=injected(request,authority,"ok");
    const auto first=caller.send(chain::kExecute,input)->last();
    LAPILLI_CHECK_EQ(status_of(first),std::string("succeeded"));
    LAPILLI_CHECK(first.dump().find("canary")==std::string::npos && first.dump().find("v4.public.")==std::string::npos);
    const Caller reconnect("concordia","excubitor",authority);
    const auto replay=reconnect.send(chain::kExecute,request.execute())->last();
    LAPILLI_CHECK(first.at("data").at("result")==replay.at("data").at("result"));
    auto reuse=action_for("runtime-reuse","injected","restart").execute();
    reuse.set("runtimeEnv",input.at("runtimeEnv"));
    LAPILLI_CHECK_EQ(status_of(reconnect.send(chain::kExecute,reuse)->last()),std::string("failed"));
    signal_stage("check-runtime");
    eventually([]{return std::filesystem::exists("checked-runtime");});
    for (const std::string service:{"injected","cernere"}) {
        auto stop=action_for("stop-"+service,service,"stop").execute();
        LAPILLI_CHECK_EQ(status_of(caller.send(chain::kExecute,stop)->last()),std::string("succeeded"));
    }
}
} // namespace

LAPILLI_TEST("packaged Ex: local v4, IPC v2, authenticated lifecycle, reconnect and durable replay") {
    const auto* root = std::getenv("XDG_RUNTIME_DIR");
    const auto* secret = std::getenv("EXCUBITOR_MASTER_KEY");
    if (!root || !secret || std::filesystem::current_path() != root || !std::filesystem::exists(".sfpc-lab"))
        throw std::runtime_error("use sfpc_package.py");
    setup_vault();
    auto registered=members();
    registered.at("concordia").scopes.push_back("service:inject");
    const test::FakeAuthority authority(identity_of("cernere"), "cernere", registered);
    lapilli::Json config;
    config["serviceRuntimeConfigs"]["excubitor"]["serviceLink"] = {
        {"privateKey", identity_of("excubitor").private_key_pem}, {"cernereKey", authority.key()},
        {"clientId", test::FakeAuthority::client_id("excubitor")}, {"clientSecret", test::FakeAuthority::client_secret("excubitor")}};
    config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]={
        {"keys",lapilli::Json::array({{{"kid","test"},{"public_key",authority.signing_public_key()}}})},
        {"validUntil",portus::iso_time(now_ms()+240000)},{"revoked",{"withdrawn"}}};
    auto blob = secrets::seal_encrypted_blob(config, secret, lapilli::crypto::random_bytes(16), lapilli::crypto::random_bytes(12));
    lapilli::fs::write_file("config.enc", lapilli::json::stringify(blob), true);
    wait_for_backend("up", authority);

    Asked start;
    start.action = "start";
    const auto execute = start.execute();
    Json seq;
    {
        const Caller caller("concordia", "excubitor", authority);
        const auto expired = authority.credential("concordia", "excubitor", [](Json& claims) {
            claims.set("exp", portus::iso_time(now_ms() - 1000));
        });
        LAPILLI_CHECK(caller.note(chain::kExecute, execute, expired).starts_with("error "));
        LAPILLI_CHECK_EQ(caller.note(chain::kGetStatus, start.query()), std::string("error NOT_FOUND"));
        const auto first = caller.send(chain::kExecute, execute)->next();
        LAPILLI_CHECK_EQ(first.note, std::string());
        LAPILLI_CHECK_EQ(first.body.at("chainState").as_string(), std::string("pending"));
        seq = first.body.at("seq");
    }
    const auto read = Json::object({{"chain", start.chain}, {"call", "1.1"}, {"afterSeq", seq}});
    Json result;
    {
        const Caller caller("concordia", "excubitor", authority);
        const Json last = caller.send(portus::kReadChainOperation, read)->last();
        LAPILLI_CHECK_EQ(status_of(last), std::string("succeeded"));
        result = last.at("data").at("result");
        LAPILLI_CHECK_EQ(result.at("outcome").as_string(), std::string("started"));
        LAPILLI_CHECK(caller.send(chain::kExecute, execute)->last().at("data").at("result") == result);
        LAPILLI_CHECK(Json::parse(caller.note(chain::kGetResult, start.query())).at("data").at("result") == result);
        LAPILLI_CHECK_EQ(status_of(Json::parse(caller.note(chain::kGetStatus, start.query()))), std::string("succeeded"));
        signal_stage("running");
        eventually([] { return std::filesystem::exists("checked"); });

        Asked stop;
        stop.chain = stop.idem = stop.kick = "stop-alpha";
        stop.action = "stop";
        LAPILLI_CHECK_EQ(status_of(caller.send(chain::kExecute, stop.execute())->last()), std::string("succeeded"));
        runtime_checks(caller,authority);
        Asked broken;
        broken.chain = broken.idem = broken.kick = "broken";
        broken.action = "start";
        broken.args.set("code", "broken");
        const Json failed = caller.send(chain::kExecute, broken.execute())->last();
        LAPILLI_CHECK_EQ(failed.at("data").at("result").at("error").at("kind").as_string(), std::string("build-failed"));
    }
    signal_stage("restart");
    wait_for_backend("restarted", authority);
    const Caller caller("concordia", "excubitor", authority);
    const auto replay=action_for("runtime-ok","injected").execute();
    LAPILLI_CHECK_EQ(status_of(caller.send(chain::kExecute,replay)->last()),std::string("succeeded"));
    LAPILLI_CHECK(caller.send(portus::kReadChainOperation, read)->last().at("data").at("result") == result);
    LAPILLI_CHECK(caller.send(chain::kExecute, execute)->last().at("data").at("result") == result);
}
