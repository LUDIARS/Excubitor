// Domain: test-environment
// Runs in a private XDG_RUNTIME_DIR created by sfpc_package.py. Only this process
// has the throwaway authority and caller. The other end is the packaged backend.
#include "support/service_caller.hpp"
#include "secrets/encrypted_blob.hpp"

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
} // namespace

LAPILLI_TEST("packaged Ex: local v4, IPC v2, authenticated lifecycle, reconnect and durable replay") {
    const auto* root = std::getenv("XDG_RUNTIME_DIR");
    const auto* secret = std::getenv("EXCUBITOR_MASTER_KEY");
    if (!root || !secret || std::filesystem::current_path() != root || !std::filesystem::exists(".sfpc-lab"))
        throw std::runtime_error("use sfpc_package.py");
    const test::FakeAuthority authority(identity_of("cernere"), "cernere", members());
    lapilli::Json config;
    config["serviceRuntimeConfigs"]["excubitor"]["serviceLink"] = {
        {"privateKey", identity_of("excubitor").private_key_pem}, {"cernereKey", authority.key()},
        {"clientId", test::FakeAuthority::client_id("excubitor")}, {"clientSecret", test::FakeAuthority::client_secret("excubitor")}};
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
    LAPILLI_CHECK(caller.send(portus::kReadChainOperation, read)->last().at("data").at("result") == result);
    LAPILLI_CHECK(caller.send(chain::kExecute, execute)->last().at("data").at("result") == result);
}
