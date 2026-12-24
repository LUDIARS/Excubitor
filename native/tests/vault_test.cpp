// Domain: secrets
// Vault reading against the fixtures sealed by the Node Vault code (make-crypto-fixtures.ts).
#include "support/test_support.hpp"
#include "vault/vault.hpp"
#include "vault/vault_doc.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

using namespace excubitor;
using excubitor::test::TempDir;
using Json = lapilli::Json;

namespace {

Json expected() { return lapilli::json::parse(test::fixture("crypto/expected.json")); }

std::shared_ptr<vault::DataKey> fixture_key() {
    return vault::DataKey::with_key(*lapilli::crypto::from_hex(expected()["dek_hex"].get<std::string>()));
}

/** A Vault directory with the shared fixture and (optionally) the project fixture bound to `code`. */
void write_vault(const TempDir& dir, const std::vector<std::string>& project_ids = {}) {
    dir.write("vault.json", test::fixture("crypto/vault.json"));
    if (project_ids.empty()) return;
    const Json project = lapilli::json::parse(test::fixture("crypto/project-entries.json"));
    Json inventory = {{"version", 1}, {"projects", Json::array()}};
    for (const std::string& id : project_ids) {
        inventory["projects"].push_back({{"id", id}, {"name", id + " name"}});
        Json doc = {{"version", 1}, {"entries", project["entries"]}, {"bindings", {{"demo", Json::array({"PROJECT_ONLY"})}}}};
        dir.write("vault-projects/" + lapilli::crypto::sha256_hex(id) + "/vault.json", lapilli::json::stringify(doc));
    }
    dir.write("vault-projects.json", lapilli::json::stringify(inventory));
}

} // namespace

LAPILLI_TEST("envFor opens the bound values in binding order") {
    TempDir dir;
    write_vault(dir);
    vault::Vault shared(dir.str(), fixture_key());
    const auto demo = shared.env_for("demo");
    LAPILLI_CHECK(demo.has_value());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(demo->env), lapilli::json::stringify(expected()["vault_env"]["demo"]["env"]));
    LAPILLI_CHECK(demo->missing.empty());
    const auto other = shared.env_for("other");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(other->env), std::string(R"({"EMPTY_VALUE":""})"));
    LAPILLI_CHECK(other->missing == std::vector<std::string>{"MISSING_NAME"});
    LAPILLI_CHECK(!shared.env_for("unbound").has_value());
    LAPILLI_CHECK(!shared.source_peer_id().has_value());
}

LAPILLI_TEST("resolve_vault_env refuses missing values and returns {} when unbound") {
    TempDir dir;
    write_vault(dir);
    vault::SharedVault shared(dir.str(), fixture_key());
    bool threw = false;
    try {
        vault::resolve_vault_env("other", true, shared, {});
    } catch (const std::runtime_error& error) {
        threw = true;
        LAPILLI_CHECK_EQ(std::string(error.what()), std::string("service other uses Vault values that are not set: MISSING_NAME"));
    }
    LAPILLI_CHECK(threw);
    LAPILLI_CHECK(vault::resolve_vault_env("unbound", true, shared, {}).empty());
}

LAPILLI_TEST("a project Vault adds its values under the project AAD") {
    TempDir dir;
    write_vault(dir, {"demo-project"});
    vault::Vault shared(dir.str(), fixture_key());
    const auto demo = shared.env_for("demo");
    Json want = expected()["vault_env"]["demo"]["env"];
    want["PROJECT_ONLY"] = "project-secret";
    LAPILLI_CHECK_EQ(lapilli::json::stringify(demo->env), lapilli::json::stringify(want));
}

LAPILLI_TEST("a service bound to two project Vaults is refused") {
    TempDir dir;
    write_vault(dir, {"demo-project", "second"});
    vault::Vault shared(dir.str(), fixture_key());
    LAPILLI_CHECK_THROWS_AS(shared.env_for("demo"), std::runtime_error);
}

LAPILLI_TEST("the wrong key and the wrong AAD do not authenticate") {
    TempDir dir;
    write_vault(dir);
    vault::Vault wrong(dir.str(), vault::DataKey::with_key(std::string(32, '\0')));
    LAPILLI_CHECK_THROWS_AS(wrong.env_for("demo"), std::runtime_error);
    const Json project = lapilli::json::parse(test::fixture("crypto/project-entries.json"));
    const std::string dek = *lapilli::crypto::from_hex(expected()["dek_hex"].get<std::string>());
    LAPILLI_CHECK_THROWS_AS(vault::open_value(dek, "PROJECT_ONLY", project["entries"]["PROJECT_ONLY"]["sealed"]),
                            std::runtime_error);
    LAPILLI_CHECK_EQ(vault::open_value(dek, R"(["project","demo-project","PROJECT_ONLY"])",
                                       project["entries"]["PROJECT_ONLY"]["sealed"]),
                     std::string("project-secret"));
}

LAPILLI_TEST("a site with a source peer fails closed") {
    TempDir dir;
    dir.write("vault.json", R"({"version":1,"source_peer_id":"hq"})");
    vault::SharedVault site(dir.str(), fixture_key());
    LAPILLI_CHECK(site.with([](vault::Vault& own) { return own.source_peer_id(); }) == std::optional<std::string>("hq"));
    LAPILLI_CHECK_THROWS_AS(vault::resolve_vault_env("demo", true, site, {}), std::runtime_error);
}

LAPILLI_TEST("vault.json is validated and legacy entries normalized") {
    LAPILLI_CHECK_THROWS_AS(vault::parse_vault(R"({"version":2})"), vault::VaultDocError);
    LAPILLI_CHECK_THROWS_AS(vault::parse_vault(R"({"version":1,"bindings":{"a":"x"}})"), vault::VaultDocError);
    LAPILLI_CHECK_THROWS_AS(vault::parse_vault(R"({"version":1,"source_peer_id":3})"), vault::VaultDocError);
    const vault::VaultDoc doc = vault::parse_vault(
        R"({"version":1,"entries":{"A":{"sealed":{"iv":"","tag":"","ct":""},"updated_at":1,"secret":false},)"
        R"("B":{"sealed":{"iv":"","tag":"","ct":""},"updated_at":1}}})");
    LAPILLI_CHECK_EQ(doc.entries["A"]["visibility"].get<std::string>(), std::string("shared"));
    LAPILLI_CHECK_EQ(doc.entries["B"]["visibility"].get<std::string>(), std::string("secret"));
    LAPILLI_CHECK(vault::read_vault("definitely/missing/vault.json").entries.empty());
}
