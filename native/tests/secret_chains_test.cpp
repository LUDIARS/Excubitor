// Domain: secrets
// secrets.resolve as a chain (spec/interface/secrets.md): who gets which values over HTTPS and over Celeritas, how each failure
// ends, and that no value reaches the ledger or a screen.
#include "backend/chain_routes.hpp"
#include "backend/vault_routes.hpp"
#include "chain/service_node.hpp"
#include "db/excubitor_schema.hpp"
#include "secrets/service_agent_token.hpp"
#include "support/fake_authority.hpp"
#include "support/test_support.hpp"
#include "support/throwaway_identity.hpp"
#include "vault/vault_source.hpp"

#include <lapilli/test/check.hpp>

#include <condition_variable>
#include <mutex>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;

namespace {

/** Long enough for any machine: a test never waits for this to pass. */
constexpr std::chrono::seconds kLong{60};

/** The backend's part that gives secrets away. */
struct Site {
    test::TempDir dir;
    std::unique_ptr<db::SharedDatabase> database;
    vault::SharedVault vault{dir.file("vault")};
    chain::HttpChains http;
    std::unique_ptr<chain::ChainLedger> ledger;
    chain::LedgerLock lock{":memory:"};
    chain::NodeChains carriage{[](const portus::ChainKey&, portus::ChainEnvelope&, const portus::ChainUnit*) {}, [](int, const std::string&, const Json&) {}};
    std::unique_ptr<chain::ServiceChains> chains;
    std::unique_ptr<vault::SecretChains> secrets;
    std::unique_ptr<be::ApiRouter> router;
    std::mutex mutex;
    std::condition_variable changed;
    std::string logs;
    /** What the head office does; it waits while `held`. */
    std::function<vault::SourcedEnv()> head_office = [] { return vault::SourcedEnv{Json{{"FAR", "far-value"}}, false}; };
    bool held = false;
    int asked = 0;

    Site() {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database created(path, true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(path);
        vault.with([](vault::Vault& own) {
            own.set_entry("DB_PASSWORD", "hidden-value", "secret", 1);
            own.set_entry("REGION", "tokyo", "shared", 1);
            own.set_bindings("actio", {"DB_PASSWORD", "REGION"});
            own.set_bindings("broken", {"NOT_SET"});
        });
        open();
    }
    ~Site() {
        hold(false);
        close();
    }
    Site(const Site&) = delete;
    Site& operator=(const Site&) = delete;

    void open() {
        const auto log = [this](int, const std::string& message, const Json& fields) {
            std::lock_guard guard(mutex);
            logs += message + " " + lapilli::json::stringify(fields) + "\n";
        };
        ledger = std::make_unique<chain::ChainLedger>(*database);
        chain::ServiceChainsDeps deps;
        deps.ledger = ledger.get();
        deps.lock = &lock;
        deps.send = [this](const portus::ChainOutgoing& frame) {
            if (!carriage.send(frame)) http.send(frame);
        };
        deps.release = [this](const portus::ChainDestination& to) { carriage.release(to); };
        deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        deps.now_ms = portus::now_ms;
        deps.log = log;
        chains = std::make_unique<chain::ServiceChains>(std::move(deps), std::vector{vault::secret_chain_declaration()});
        chains->start();
        http.use(*chains);
        carriage.use(*chains);
        const vault::VaultSource source = [this](vault::SharedVault&, const std::string&, bool, const std::string&) {
            std::unique_lock guard(mutex);
            ++asked;
            changed.notify_all();
            changed.wait_for(guard, kLong, [&] { return !held; });
            return head_office();
        };
        const auto cache = [](const std::string&) { return true; };
        secrets = std::make_unique<vault::SecretChains>(vault::SecretChainsDeps{chains.get(), &vault, source, cache, log});
        router = std::make_unique<be::ApiRouter>(be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }});
        be::add_chain_routes(*router, http);
        be::VaultRoutesDeps routes;
        routes.vault = &vault;
        routes.vault_source = source;
        routes.cache_allowed = cache;
        routes.peer_exists = [](const std::string&) { return true; };
        routes.master_secret = [] { return std::string("master"); };
        routes.legacy_token = "shared-token";
        routes.now_ms = portus::now_ms;
        routes.log = [](const std::string&, int, const std::string&, const Json&) {};
        routes.chains = &http;
        routes.secret_chains = secrets.get();
        be::add_vault_routes(*router, routes);
    }
    void close() {
        secrets->stop();
        chains->stop();
    }
    void hold(bool on) {
        std::lock_guard guard(mutex);
        held = on;
        changed.notify_all();
    }
    void until_asked(int times) {
        std::unique_lock guard(mutex);
        LAPILLI_CHECK(changed.wait_for(guard, kLong, [&] { return asked == times; }));
    }
    void at_a_site() {
        vault.with([](vault::Vault& own) { own.set_source_peer("head-office"); });
    }

    be::LocalResponse call(const std::string& method, const std::string& path, const std::string& body, const std::string& token, const std::string& query = {}) {
        be::LocalRequest request;
        request.method = method;
        request.target = request.path = path;
        request.query = query;
        request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        if (!token.empty()) request.headers.emplace_back("Authorization", "Bearer " + token);
        request.body = body;
        return router->handle(request).value();
    }
    be::LocalResponse ask(const std::string& chain, const std::string& service, const std::string& token, const std::string& more = {}, int wait_ms = 5000) {
        return call("POST", "/api/v1/secrets/resolve",
                    R"({"ctx":{"chain":")" + chain + R"(","call":"1","unitLimit":8,"waitMs":)" + std::to_string(wait_ms) + R"(},"service":")" + service + "\"" + more + "}", token);
    }
    /** Every byte the database holds of the chains. */
    std::string saved() {
        return database->with([](db::Database& db) {
            std::string all;
            for (const auto& row : db.all("SELECT * FROM process_chains")) {
                for (const auto& cell : row) all += db::as_text(cell).value_or("") + "\n";
            }
            return all;
        });
    }
};

std::string own_token(const std::string& service) { return secrets::service_agent_token(service, "master"); }

/** "succeeded unit unit:status(kind)" with the root last, or "409 CODE". */
std::string shown(const be::LocalResponse& response) {
    const Json said = lapilli::json::parse(response.body);
    if (!said.contains("chainState")) return std::to_string(response.status) + " " + (said["error"].is_object() ? said["error"]["code"] : said["error"]).get<std::string>();
    std::string out = said["chainState"];
    std::vector<Json> rows(said["trace"].begin(), said["trace"].end());
    std::ranges::sort(rows, std::ranges::greater{}, [](const Json& row) { return row["unit"].get<std::string>().size(); });
    for (const Json& row : rows) {
        out += " " + row["name"].get<std::string>();
        if (row.contains("error")) out += "(" + row["error"]["kind"].get<std::string>() + ")";
    }
    return out;
}

} // namespace

LAPILLI_TEST("the values of one service for its own token, and never in the ledger, the log or a screen's answer") {
    Site site;
    const auto given = site.ask("c-1", "actio", own_token("actio"));
    LAPILLI_CHECK_EQ(shown(given), std::string("succeeded vault-read secret-resolve"));
    LAPILLI_CHECK_EQ(lapilli::json::parse(given.body)["data"], (Json{{"secrets", {{"DB_PASSWORD", "hidden-value"}, {"REGION", "tokyo"}}}, {"project_id", nullptr}, {"environment", nullptr}, {"source", "vault"}}));
    LAPILLI_CHECK_EQ(lapilli::json::parse(site.ask("c-2", "actio", "shared-token", R"(,"keys":["REGION"])").body)["data"]["secrets"], (Json{{"REGION", "tokyo"}}));
    // The same request reads it again; the others get nothing out of its name.
    LAPILLI_CHECK_EQ(site.ask("c-1", "actio", own_token("actio")).body, given.body);
    LAPILLI_CHECK_EQ(shown(site.call("GET", "/api/chains/c-1/1", "", "", "afterSeq=0")), std::string("404 CHAIN_NOT_FOUND"));
    LAPILLI_CHECK_EQ(shown(site.ask("c-1", "actio", "wrong")), std::string("401 unauthorized"));
    LAPILLI_CHECK_EQ(shown(site.ask("c-1", "actio", own_token("other"))), std::string("403 service_mismatch"));
    LAPILLI_CHECK_EQ(shown(site.ask("c-1", "actio", own_token("actio"), R"(,"keys":["REGION"])")), std::string("409 CHAIN_CONFLICT"));
    const std::string saved = site.saved();
    LAPILLI_CHECK(saved.find("vault-read") != std::string::npos);
    LAPILLI_CHECK(saved.find("hidden-value") == std::string::npos && site.logs.find("hidden-value") == std::string::npos);

    // After a restart the values are gone, and the same request does not run again.
    site.close();
    site.open();
    LAPILLI_CHECK_EQ(shown(site.ask("c-1", "actio", own_token("actio"))), std::string("410 CHAIN_GONE"));
}

LAPILLI_TEST("each reason for no values is its own, and one missing name gives none") {
    Site site;
    LAPILLI_CHECK_EQ(shown(site.ask("c-1", "nobody", own_token("nobody"))), std::string("failed vault-read secret-resolve(no-mapping)"));
    LAPILLI_CHECK_EQ(shown(site.ask("c-2", "broken", own_token("broken"))), std::string("failed vault-read(value-not-set) secret-resolve(child-failed)"));
    const auto unbound = site.ask("c-3", "actio", own_token("actio"), R"(,"keys":["REGION","OTHER"])");
    LAPILLI_CHECK_EQ(shown(unbound), std::string("failed vault-read secret-resolve(keys-not-bound)"));
    LAPILLI_CHECK(unbound.body.find("tokyo") == std::string::npos);
    site.at_a_site();
    const auto fails = [&](const char* chain, std::string_view kind, bool dropped) {
        site.head_office = [=]() -> vault::SourcedEnv { throw vault::SourceError(kind, "reason with a path", dropped); };
        const auto answer = site.ask(chain, "far", own_token("far"));
        LAPILLI_CHECK(answer.body.find("a path") == std::string::npos);
        LAPILLI_CHECK_EQ(answer.body.find(R"("effect":"committed")") != std::string::npos, dropped);
        return shown(answer);
    };
    LAPILLI_CHECK_EQ(fails("c-4", vault::SourceError::kUnavailable, false), std::string("failed vault-read source-fetch(source-unavailable) secret-resolve(child-failed)"));
    LAPILLI_CHECK_EQ(fails("c-5", vault::SourceError::kRevoked, true), std::string("failed vault-read source-fetch(source-revoked) secret-resolve(child-failed)"));
    site.head_office = []() -> vault::SourcedEnv { throw vault::MissingValuesError("A"); };
    LAPILLI_CHECK_EQ(shown(site.ask("c-6", "far", own_token("far"))), std::string("failed vault-read source-fetch(value-not-set) secret-resolve(child-failed)"));
}

LAPILLI_TEST("a slow head office: pending in time, two at once for one service, the rest on the same request again") {
    Site site;
    site.at_a_site();
    site.hold(true);
    const std::string token = own_token("far");
    LAPILLI_CHECK(shown(site.ask("c-1", "far", token, {}, 20)).starts_with("pending"));
    LAPILLI_CHECK(shown(site.ask("c-2", "far", token, {}, 20)).starts_with("pending"));
    site.until_asked(2);
    LAPILLI_CHECK_EQ(shown(site.ask("c-3", "far", token)), std::string("429 CHAIN_BUSY"));
    LAPILLI_CHECK(shown(site.ask("c-1", "far", token, {}, 20)).starts_with("pending"));
    LAPILLI_CHECK(shown(site.ask("c-4", "other", own_token("other"), {}, 20)).starts_with("pending"));
    site.hold(false);
    for (const char* chain : {"c-1", "c-2"}) {
        auto given = site.ask(chain, "far", token);
        for (int i = 0; i < 6000 && shown(given).starts_with("pending"); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            given = site.ask(chain, "far", token);
        }
        LAPILLI_CHECK_EQ(shown(given), std::string("succeeded vault-read source-fetch secret-resolve"));
        LAPILLI_CHECK(given.body.find("far-value") != std::string::npos);
    }
}

LAPILLI_TEST("over Celeritas: a service with the right gets what is bound to its own name") {
    Site site;
    const auto key_of = [](const celeritas::Identity& identity) { return celeritas::public_key_sha256(identity.certificate_pem).value(); };
    const auto cernere = test::throwaway_identity(), own = test::throwaway_identity(), actio = test::throwaway_identity();
    const std::string suffix = "-" + std::to_string(portus::now_ms());
    test::FakeAuthority authority(cernere, "cernere" + suffix, {{"excubitor", {.key = key_of(own), .may_call = {}, .scopes = {}}}, {"actio", {.key = key_of(actio), .may_call = {"excubitor"}, .scopes = {"secret:read"}}}});
    chain::ServiceLink link;
    link.private_key = own.private_key_pem;
    link.authority_keys = {authority.key()};
    link.client_id = authority.client_id("excubitor");
    link.client_secret = authority.client_secret("excubitor");
    chain::ServiceNode node(link, {"excubitor" + suffix, "cernere" + suffix}, [](const std::string&) {});
    node.open({site.secrets->operation(site.carriage, [&](const std::string& service, const std::string& scope) { return node.has_scope(service, scope); })});
    const auto told = [&] {
        for (int i = 0; i < 6000 && node.revision() != authority.revision(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        LAPILLI_CHECK_EQ(node.revision(), authority.revision());
    };
    told();
    celeritas::NodeOptions options;
    options.service = "actio";
    options.local = false;
    options.identity = actio;
    options.peer_check = [&](const celeritas::PeerKey& key) { return key.sha256 == key_of(own) ? std::optional<std::string>("excubitor") : std::nullopt; };
    const auto client = celeritas::Node::start(std::move(options));
    LAPILLI_CHECK(client.node != nullptr);
    const auto ask = [&](const char* chain, portus::Json more) {
        portus::Json params = portus::Json::object({{"ctx", portus::Json::object({{"chain", chain}, {"call", "1"}, {"unitLimit", 8}, {"waitMs", 5000}})}});
        for (const auto& [name, value] : more.members()) params.set(name, value);
        celeritas::Outgoing request;
        request.operation = chain::kSecretsResolve;
        request.contract_version = chain::kOwnContractVersion;
        request.service_auth = authority.credential("actio", "excubitor");
        request.params = portus::cbor_encode(params).bytes.value();
        return client.node->peer({.service = "excubitor", .local_name = "excubitor" + suffix}).call(std::move(request), kLong);
    };
    const auto given = ask("c-1", portus::Json::object({{"keys", portus::Json::array({"DB_PASSWORD"})}}));
    LAPILLI_CHECK(given.body.has_value());
    if (given.body) LAPILLI_CHECK_EQ(given.body->at("data").at("secrets").dump(), std::string(R"({"DB_PASSWORD":"hidden-value"})"));
    // Larger than one frame: it comes in parts and is whole again here.
    const std::string bundle(60'000, 'b');
    site.vault.with([&](vault::Vault& own_vault) {
        own_vault.set_entry("BUNDLE", bundle, "secret", 1);
        own_vault.set_bindings("actio", {"DB_PASSWORD", "REGION", "BUNDLE"});
    });
    const auto large = ask("c-large", portus::Json::object({{"keys", portus::Json::array({"BUNDLE"})}}));
    LAPILLI_CHECK(large.body.has_value());
    if (large.body) LAPILLI_CHECK(large.body->at("data").at("secrets").at("BUNDLE").as_string() == bundle);
    // Another service's name is nothing it can say.
    const auto other = ask("c-2", portus::Json::object({{"service", "broken"}}));
    LAPILLI_CHECK(other.refused && other.refused->code == static_cast<std::uint16_t>(chain::OwnError::invalid_argument));
    authority.change([](auto& members) { members["actio"].scopes.clear(); });
    told();
    const auto denied = ask("c-3", portus::Json::object());
    LAPILLI_CHECK(denied.refused && denied.refused->code == static_cast<std::uint16_t>(chain::OwnError::forbidden));
    client.node->stop();
    node.stop();
    site.close();
    site.carriage.shut();
}
