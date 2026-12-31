// Domain: secrets
// config.enc, master key, domain root and exsa1 tokens. The fixtures were written by the Node
// code (scripts/native/make-crypto-fixtures.ts); other expected values were recorded from Node v22.
#include "secrets/cipher.hpp"
#include "secrets/config_store.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/encrypted_blob.hpp"
#include "secrets/key_store.hpp"
#include "secrets/master_key.hpp"
#include "secrets/service_agent_token.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

using namespace excubitor;
using excubitor::test::FakeEnv;
using excubitor::test::TempDir;
using Json = lapilli::Json;

namespace {

Json expected() { return lapilli::json::parse(test::fixture("crypto/expected.json")); }

} // namespace

LAPILLI_TEST("config.enc written by Node opens with the master secret, key order kept") {
    const Json blob = lapilli::json::parse(test::fixture("crypto/config.enc"));
    LAPILLI_CHECK(secrets::is_encrypted_blob(blob));
    const auto opened = secrets::open_encrypted_blob(blob, expected()["master_secret"].get<std::string>());
    LAPILLI_CHECK(opened.has_value());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(*opened), lapilli::json::stringify(expected()["config"]));
    LAPILLI_CHECK(!secrets::open_encrypted_blob(blob, "another secret").has_value());
}

LAPILLI_TEST("an encrypted blob round-trips and refuses tampering") {
    Json value = Json::object();
    value["settings"] = {{"domainRoot", ".example.test"}};
    Json blob = secrets::seal_encrypted_blob(value, "secret", std::string(16, 's'), std::string(12, 'i'));
    const auto opened = secrets::open_encrypted_blob(blob, "secret");
    LAPILLI_CHECK(opened.has_value() && *opened == value);
    blob["tag"] = lapilli::crypto::base64_encode(std::string(16, '\0'));
    LAPILLI_CHECK(!secrets::open_encrypted_blob(blob, "secret").has_value());
    Json not_blob = Json::object();
    not_blob["v"] = 2;
    LAPILLI_CHECK(!secrets::is_encrypted_blob(not_blob));
}

LAPILLI_TEST("AES-256-GCM binds the AAD") {
    const std::string key(32, 'k');
    const std::string iv(12, 'v');
    std::string tag;
    const std::string sealed = secrets::aes_256_gcm_seal(key, iv, "NAME", "value", tag);
    LAPILLI_CHECK(secrets::aes_256_gcm_open(key, iv, "NAME", sealed, tag) == std::optional<std::string>("value"));
    LAPILLI_CHECK(!secrets::aes_256_gcm_open(key, iv, "OTHER", sealed, tag).has_value());
}

LAPILLI_TEST("exsa1 tokens match the Node derivation") {
    const Json tokens = expected()["service_agent_tokens"];
    const std::string secret = expected()["master_secret"].get<std::string>();
    for (const auto& [code, token] : tokens.items()) {
        LAPILLI_CHECK_EQ(secrets::service_agent_token(code, secret), token.get<std::string>());
    }
    LAPILLI_CHECK_EQ(secrets::service_agent_token("Abc_9", "k"),
                     std::string("exsa1.Abc_9.iswPl1k-Sl2J9mJmLUuuEFQFUyqrG5-RVWF_yTAx0-E"));
    LAPILLI_CHECK(!secrets::is_service_code("-x"));
    LAPILLI_CHECK(!secrets::is_service_code(""));
    LAPILLI_CHECK_THROWS(secrets::service_agent_token("a b", secret));
}

LAPILLI_TEST("normalize_domain_root follows Node") {
    LAPILLI_CHECK_EQ(secrets::normalize_domain_root("Example.COM/"), std::string(".example.com"));
    LAPILLI_CHECK_EQ(secrets::normalize_domain_root(" localhost "), std::string("localhost"));
    LAPILLI_CHECK_EQ(secrets::normalize_domain_root(".a.b"), std::string(".a.b"));
    LAPILLI_CHECK_EQ(secrets::normalize_domain_root("ok-1.example.jp//"), std::string(".ok-1.example.jp"));
    for (const char* bad : {"http://x.com", "a b.com", "single", "x,y.com", "-bad.com", ""}) {
        LAPILLI_CHECK_THROWS_AS(secrets::normalize_domain_root(bad), std::invalid_argument);
    }
}

LAPILLI_TEST("ConfigStore reads config.enc with EXCUBITOR_MASTER_KEY and never fails loudly") {
    TempDir dir;
    Json config = Json::object();
    config["settings"] = {{"domainRoot", "Example.COM"}};
    config["serviceRuntimeConfigs"] = {{"demo", {{"b", 1}, {"a", Json::array({true})}}}, {"broken", "text"}};
    config["services"] = {{"legacy", {{"project_id", "p"}, {"environment", "dev"}, {"inject", true}}}};
    dir.write("config.enc", lapilli::json::stringify(
                                secrets::seal_encrypted_blob(config, "env-key", std::string(16, 'a'), std::string(12, 'b'))));
    FakeEnv env({{"EXCUBITOR_CONFIG_PATH", dir.file("config.enc")}, {"EXCUBITOR_MASTER_KEY", "env-key"}});
    secrets::MasterKeys keys(env);
    secrets::ConfigStore store(env, keys);
    LAPILLI_CHECK_EQ(secrets::domain_root(env, store), std::string(".example.com"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(*store.service_runtime_config("demo")), std::string(R"({"b":1,"a":[true]})"));
    LAPILLI_CHECK(!store.service_runtime_config("absent").has_value());
    LAPILLI_CHECK_THROWS_AS(store.service_runtime_config("broken"), secrets::ServiceRuntimeConfigValidationError);
    LAPILLI_CHECK_THROWS_AS(store.service_runtime_config("Upper"), secrets::ServiceRuntimeConfigValidationError);
    LAPILLI_CHECK(store.service_infisical("legacy").has_value());
    LAPILLI_CHECK(store.warnings().empty());

    FakeEnv env_override({{"EXCUBITOR_CONFIG_PATH", dir.file("config.enc")}, {"EXCUBITOR_MASTER_KEY", "env-key"},
                          {"EXCUBITOR_DOMAIN_ROOT", "other.test"}});
    secrets::ConfigStore store_override(env_override, keys);
    LAPILLI_CHECK_EQ(secrets::domain_root(env_override, store_override), std::string(".other.test"));

    FakeEnv wrong({{"EXCUBITOR_CONFIG_PATH", dir.file("config.enc")}, {"EXCUBITOR_MASTER_KEY", "wrong"}});
    secrets::MasterKeys wrong_keys(wrong);
    secrets::ConfigStore wrong_store(wrong, wrong_keys);
    LAPILLI_CHECK(wrong_store.value().empty());
    LAPILLI_CHECK(!wrong_store.warnings().empty());

    FakeEnv missing({{"EXCUBITOR_CONFIG_PATH", dir.file("absent.enc")}, {"EXCUBITOR_MASTER_KEY", "k"}});
    secrets::MasterKeys missing_keys(missing);
    secrets::ConfigStore missing_store(missing, missing_keys);
    LAPILLI_CHECK(missing_store.value().empty());
    LAPILLI_CHECK(missing_store.warnings().empty());
    LAPILLI_CHECK_EQ(secrets::domain_root(missing, missing_store), std::string());
}

LAPILLI_TEST("the master key is read from the key store and never created") {
    TempDir dir;
    FakeEnv env({{"EXCUBITOR_MASTER_KEY_DIR", dir.str()}});
    secrets::MasterKeys absent(env);
    LAPILLI_CHECK_THROWS_AS(absent.current(), secrets::KeyStoreError);
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(secrets::key_location(dir.str(), "master.key").path)));

    const std::string key(32, '\x07');
#ifdef _WIN32
    dir.write("master.key.dpapi", lapilli::crypto::base64_encode(secrets::dpapi_protect(key)) + "\r\n");
#else
    dir.write("master.key", lapilli::crypto::base64_encode(key) + "\n");
#endif
    secrets::MasterKeys stored(env);
    LAPILLI_CHECK_EQ(stored.current(), lapilli::crypto::base64_encode(key));
    LAPILLI_CHECK_EQ(stored.legacy().size(), std::size_t(1));

    FakeEnv override_env({{"EXCUBITOR_MASTER_KEY", "explicit"}});
    secrets::MasterKeys explicit_keys(override_env);
    LAPILLI_CHECK_EQ(explicit_keys.current(), std::string("explicit"));
    LAPILLI_CHECK(explicit_keys.legacy().empty());
}
