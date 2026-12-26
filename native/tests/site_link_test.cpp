// Domain: federation
// Two sites that ask each other over the connection between services (spec/interface/operations.md, operation.peer.request),
// each with a real queue and a real wss entrance: what becomes of a request, who is refused, and a peer from before all that.
#include "federation/inbound_auth.hpp"
#include "operations/mesh_source.hpp"
#include "operations/site_client.hpp"
#include "operations/site_operations.hpp"
#include "operations/site_sources.hpp"
#include "revisor_build/dispatch.hpp"
#include "revisor_build/executor.hpp"
#include "revisor_build/exchange.hpp"
#include "revisor_build/site_builds.hpp"
#include "support/fake_authority.hpp"
#include "support/operation_site.hpp"

#include "chain/service_node.hpp"

using namespace excubitor;
using lapilli::Json;
using test::parse;
using test::units;
namespace fed = excubitor::federation;
namespace ops = excubitor::operations;
namespace rb = excubitor::revisor_build;

namespace {

long long now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

std::string public_key_of(const std::string& private_key) {
    const std::unique_ptr<BIO, decltype(&BIO_free)> in(BIO_new_mem_buf(private_key.data(), static_cast<int>(private_key.size())), BIO_free);
    const test::KeyHandle key(PEM_read_bio_PrivateKey(in.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
    const std::unique_ptr<BIO, decltype(&BIO_free)> out(BIO_new(BIO_s_mem()), BIO_free);
    PEM_write_bio_PUBKEY(out.get(), key.get());
    std::string pem(static_cast<std::size_t>(BIO_pending(out.get())), '\0');
    (void)BIO_read(out.get(), pem.data(), static_cast<int>(pem.size()));
    return pem;
}

/** Cernere's permissions for single operations. Thread-safety: thread-safe. */
struct Permissions {
    std::mutex mutex;
    /** By workload: the key its tokens are bound to. */
    std::map<std::string, std::string> keys;
    std::map<std::string, Json> issued;
    bool away = false;
    bool revoked = false;

    lapilli::http::ClientResponse answer(const std::string& subject, const lapilli::http::ClientRequest& request) {
        std::lock_guard lock(mutex);
        lapilli::http::ClientResponse out;
        out.status = away ? 503 : 200;
        if (away) return out;
        const Json asked = parse(request.body);
        if (request.url == "https://cr.test/token") {
            const std::string token = "grant-" + std::to_string(issued.size() + 1);
            issued[token] = Json{{"kind", "workload"}, {"sub", subject}, {"aud", asked["audience"]}, {"iat", portus::iso_time(now_ms() - 1000)}, {"exp", portus::iso_time(now_ms() + 58'000)},
                                 {"jti", token}, {"cnf", Json{{"public_key", keys[subject]}}}, {"grants", Json::array({Json{{"action", asked["action"]}, {"resource", asked["resource"]}}})}};
            out.body = lapilli::json::stringify(Json{{"access_token", token}});
        } else {
            const auto known = issued.find(asked["token"].get<std::string>());
            const bool active = !revoked && known != issued.end();
            out.body = lapilli::json::stringify(active ? Json{{"active", true}, {"claims", known->second}} : Json{{"active", false}});
        }
        return out;
    }
};

/** One site: what it does itself, and what connects it to the other. */
struct LinkedSite {
    test::OperationSite site;
    const std::string subject;
    const std::string service;
    const celeritas::Identity identity = test::throwaway_identity();
    fed::PeerStore peers{*site.database, site.env};
    /** The peer over HTTPS, when it has no link. */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> https = [](const lapilli::http::ClientRequest&) -> lapilli::http::ClientResponse { throw std::runtime_error("nothing goes over HTTPS"); };
    fed::MeshClient client;
    fed::InboundAuth auth;
    ops::Approvals approvals;
    std::unique_ptr<chain::ServiceNode> node;
    chain::OwnWork work;
    chain::HeldFiles files{now_ms};
    std::unique_ptr<ops::SiteOperations> entrance;
    std::unique_ptr<ops::SiteClient> client_there;
    std::unique_ptr<ops::SiteSources> sources;
    std::unique_ptr<rb::SiteBuilds> builds;
    std::unique_ptr<ops::PeerOperations> outgoing;

    LinkedSite(std::string workload, std::string name, Permissions& permissions)
        : subject(std::move(workload)), service(std::move(name)),
          client({&site.env, service, [] { return std::string("mesh"); }, now_ms,
                  [this, &permissions](const lapilli::http::ClientRequest& request) { return request.url.starts_with("https://cr.test/") ? permissions.answer(subject, request) : https(request); }}),
          auth({&site.env, &peers, &client, site.database.get(), [] { return std::string("mesh"); }, now_ms}) {
        permissions.keys[subject] = public_key_of(identity.private_key_pem);
        site.env.set("MESH_ID", "client");
        site.env.set("MESH_SECRET", "client-secret");
        site.env.set("MESH_KEY", identity.private_key_pem);
        site.env.set("EXCUBITOR_MASTER_KEY", "test-master-key");
    }
    ~LinkedSite() { stop(); }
    void stop() {
        if (outgoing) outgoing->stop();
        if (node) node->stop();
        work.stop();
        if (sources) sources->stop();
    }

    [[nodiscard]] test::FakeAuthority::Member member(std::set<std::string> may_call) const { return {celeritas::public_key_sha256(identity.certificate_pem).value(), std::move(may_call), {}}; }

    void open(const test::FakeAuthority& authority, const std::string& authority_name) {
        const auto is_key_of = [this](const std::string& whose, const std::string& key) { return node->is_key_of(whose, key); };
        const ops::ReauthorizeDeps permissions{&site.env, &peers, &client, &auth, now_ms, [this, is_key_of](const fed::PeerLink& peer, const ops::ApprovedScope& approved) {
                                                   const auto call = [&](const portus::Json& params, std::chrono::milliseconds wait) { return node->call(address(peer), chain::kSiteGrantRenew, 1, params, wait); };
                                                   return ops::renew_over_link(peer, approved, auth, is_key_of, call, now_ms);
                                               }};
        site.find_peer = [this](const std::string& id) { return peers.get(id); };
        site.reauthorize = [permissions](const ops::Record& operation) { return ops::reauthorize_queued(operation, permissions); };
        entrance = std::make_unique<ops::SiteOperations>(ops::SiteOperationsDeps{site.chains.get(), &site.carriage, site.operations.get(), site.accept, [this] { return site.catalog.get(); }, permissions, &approvals, is_key_of, now_ms});

        chain::ServiceLink link{service, identity.private_key_pem, {authority.key()}, "", test::FakeAuthority::client_id(service), test::FakeAuthority::client_secret(service), celeritas::RemoteListener{.address = "127.0.0.1", .port = 0}};
        node = std::make_unique<chain::ServiceNode>(std::move(link), chain::ServiceNodeNames{service + "-" + lapilli::crypto::random_hex(4), authority_name}, [](const std::string&) {});
        client_there = std::make_unique<ops::SiteClient>(ops::SiteClientDeps{&site.env, &client, &files,
                                                                             [this](const fed::PeerLink& peer, std::uint16_t operation, const portus::Json& params, std::chrono::milliseconds wait) { return node->call(address(peer), operation, 1, params, wait); },
                                                                             [this](const fed::PeerLink& peer) { return node->chains_at(address(peer)); }, [this](const std::string& to) { return node->credential(to); }, [] { return true; }});
        sources = std::make_unique<ops::SiteSources>(ops::SiteSourcesDeps{site.chains.get(), &site.carriage, &files, &auth, is_key_of, site.execute.catalog, site.execute.exec, now_ms});
        builds = std::make_unique<rb::SiteBuilds>(rb::SiteBuildsDeps{site.chains.get(), &site.carriage, &files, site.operations.get(), client_there.get(), &auth, is_key_of,
                                                                     {&site.env, site.execute.catalog, site.accept, true, rb::machine_arch()}});
        auto operations = entrance->operations(work);
        std::ranges::move(sources->operations(work), std::back_inserter(operations));
        std::ranges::move(builds->operations(work), std::back_inserter(operations));
        node->open(std::move(operations));

        ops::PeerOperationsDeps asked;
        asked.chains = site.chains.get();
        asked.env = &site.env;
        asked.client = &client;
        asked.approvals = &approvals;
        asked.chains_at = [this](const fed::PeerLink& peer) { return node->chains_at(address(peer)); };
        asked.credential = [this](const std::string& to) { return node->credential(to); };
        asked.now_ms = now_ms;
        asked.first_answer = std::chrono::seconds(5);
        asked.poll = std::chrono::milliseconds(20);
        outgoing = std::make_unique<ops::PeerOperations>(std::move(asked));
        site.route_deps.reauthorize = permissions;
        site.route_deps.approvals = &approvals;
        site.route_deps.peer_operations = outgoing.get();
        site.add_routes();
    }
    static celeritas::PeerAddress address(const fed::PeerLink& peer) { return {.service = peer.service, .url = peer.url, .local = false}; }

    /** The administrator's file: `other`, and where it is; without `url` it is asked over HTTPS. */
    void trust(const LinkedSite& other, const std::string& url) {
        Json peer{{"mode", "cr-v1"}, {"subject", other.subject}, {"audience", other.subject}};
        if (!url.empty()) peer["link"] = Json{{"service", other.service}, {"url", url}};
        site.repos.dir.write("mesh.json", lapilli::json::stringify(Json{{"version", 1},
                                                                        {"local", Json{{"subject", subject}, {"clientIdEnv", "MESH_ID"}, {"clientSecretEnv", "MESH_SECRET"}, {"privateKeyEnv", "MESH_KEY"}}},
                                                                        {"authority", Json{{"tokenUrl", "https://cr.test/token"}, {"introspectionUrl", "https://cr.test/introspect"}}},
                                                                        {"peers", Json{{"p1", peer}}}}));
        site.env.set("EXCUBITOR_MESH_SECURITY_FILE", site.repos.dir.file("mesh.json"));
        if (!peers.get("p1")) {
            fed::PeerPatch given;
            given.name = other.service;
            given.base_url = "https://peer.test";
            given.token = "t";
            peers.create("p1", given);
        }
    }
    std::string ask(const std::string& chain, const std::string& body) { return site.ask(chain, body, "/api/v1/peers/p1/operations"); }
};

struct Pair {
    Permissions permissions;
    LinkedSite here{"a/excubitor", "excubitor-a", permissions};
    LinkedSite there{"b/excubitor", "excubitor-b", permissions};
    const std::string authority_name = "cernere-" + lapilli::crypto::random_hex(4);
    test::FakeAuthority authority{test::throwaway_identity(), authority_name, {{"excubitor-a", here.member({"excubitor-b"})}, {"excubitor-b", there.member({"excubitor-a"})}}};

    Pair() {
        here.open(authority, authority_name);
        there.open(authority, authority_name);
        here.trust(there, "wss://127.0.0.1:" + std::to_string(there.node->remote_port()));
        there.trust(here, "wss://127.0.0.1:" + std::to_string(here.node->remote_port()));
        for (int i = 0; i < 1000 && (here.node->revision().empty() || there.node->revision().empty()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ~Pair() {
        // While the authority is still there to say goodbye to.
        here.stop();
        there.stop();
    }

    /** What `there` says to a request sent by hand: "ok", or the error's number and the reason. */
    std::string send(std::uint16_t operation, const Json& params) {
        const auto answer = here.node->call(LinkedSite::address({"excubitor-b", "wss://127.0.0.1:" + std::to_string(there.node->remote_port())}), operation, 1, portus::Json::parse(lapilli::json::stringify(params)), std::chrono::seconds(10));
        if (answer.refused) return std::to_string(answer.refused->code & 0xff) + " " + chain::reason_of(*answer.refused);
        return answer.body ? "ok" : "lost: " + answer.reason;
    }
    Json by_hand(const std::string& grant, const std::string& chain = "00000000000000000000000000000009") {
        return Json{{"ctx", Json{{"chain", chain}, {"call", "1"}, {"unitLimit", 64}}}, {"grant", grant}, {"request", kStop}};
    }
    std::string grant(const std::string& action = "operation:restart", const std::string& resource = "service:alpha") {
        return here.client.issue_token(fed::read_mesh_config(here.site.env), "b/excubitor", action, resource);
    }
    const Json kStop{{"target", Json{{"kind", "service"}, {"code", "alpha"}}}, {"action", "restart"}};
};

constexpr const char* kDeploy = R"("target":{"kind":"service","code":"alpha"},"action":"deploy")";

} // namespace

LAPILLI_TEST("a deployment at the other site: its units below ours, and its data at the end") {
    Pair sites;
    sites.there.site.repos.push("b.txt", "2\n");
    sites.there.site.may_build(false);
    LAPILLI_CHECK_EQ(sites.here.ask("c-1", kDeploy), std::string("200 pending"));
    sites.there.site.until_building(1);
    LAPILLI_CHECK_EQ(sites.here.ask("c-1", kDeploy), std::string("200 pending"));
    sites.there.site.may_build(true);
    const Json done = sites.here.site.ended("c-1");
    LAPILLI_CHECK_EQ(units(done), std::string("peer-operation approve remote authorize check fetch merge submodules install build restart check spawn "));
    const std::string head = test::git(sites.there.site.repos.other, {"rev-parse", "--short=12", "HEAD"}).substr(0, 12);
    LAPILLI_CHECK_EQ(done["data"]["gitHash"], Json(head));
    LAPILLI_CHECK_EQ(done["data"]["action"], Json("deploy"));
    // Once, as asked by the other site, and no token is written anywhere.
    const auto rows = sites.there.site.database->with([](db::Database& db) { return db.all("SELECT requested_by, requester_peer_id FROM federation_operations"); });
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(db::as_text(rows[0][0]).value_or(""), std::string("a/excubitor"));
    LAPILLI_CHECK(lapilli::json::stringify(done).find("grant-") == std::string::npos);
}

LAPILLI_TEST("what the other site refuses, and what comes of no permission") {
    Pair sites;
    LAPILLI_CHECK_EQ(sites.here.ask("c-1", R"("target":{"kind":"service","code":"nobody"},"action":"restart")"), std::string("200 failed"));
    LAPILLI_CHECK_EQ(units(sites.here.site.ended("c-1")), std::string("peer-operation:failed:child-failed approve remote:failed:refused "));
    LAPILLI_CHECK_EQ(sites.here.site.ended("c-1")["data"]["refusal"], Json("service_not_found"));
    sites.permissions.away = true;
    (void)sites.here.ask("c-2", kDeploy);
    LAPILLI_CHECK_EQ(units(sites.here.site.ended("c-2")), std::string("peer-operation:failed:child-failed approve:failed:authority-unavailable "));
    sites.permissions.away = false;
    LAPILLI_CHECK_EQ(sites.here.ask("c-3", R"("target":{"kind":"service","code":"alpha"},"action":"dance")"), std::string("400 invalid_body"));
}

LAPILLI_TEST("the permission is for this action, this site and this key") {
    Pair sites;
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand(sites.grant("operation:update"))), std::string("4 operation_grant_required"));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand(sites.grant("operation:restart", "service:beta"))), std::string("4 operation_grant_required"));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand("made-up")), std::string("4 workload_authentication_failed"));
    // A token of ours that another key asked for is of no use on this connection.
    const std::string own = sites.permissions.keys["a/excubitor"];
    sites.permissions.keys["a/excubitor"] = sites.permissions.keys["b/excubitor"];
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand(sites.grant())), std::string("4 invalid_workload_proof"));
    sites.permissions.keys["a/excubitor"] = own;
    Json odd = sites.by_hand(sites.grant());
    odd["more"] = 1;
    LAPILLI_CHECK(sites.send(chain::kSiteOperationRequest, odd).starts_with("3 "));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand(sites.grant())), std::string("ok"));
    // A site the administrator's file has no link for.
    sites.there.trust(sites.here, "");
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteOperationRequest, sites.by_hand(sites.grant(), "00000000000000000000000000000010")), std::string("4 peer_not_registered"));
}

LAPILLI_TEST("a new permission for a request that waited: once, for what was sent, and only while Cernere says so") {
    Pair sites;
    const ops::Scope scope{"operation:restart", "service:alpha"};
    const std::string digest(64, 'a');
    const auto renew = [&] {
        ops::Record waited;
        waited.id = "op";
        waited.action = "restart";
        waited.target = {false, "alpha"};
        waited.requester_peer_id = "p1";
        waited.meta = Json{{ops::kRequestDigestMeta, digest}, {ops::kSiteApprovalMeta, "chain:x:1"}};
        return sites.there.site.reauthorize(waited).value_or("yes");
    };
    LAPILLI_CHECK_EQ(renew(), std::string("requester_refused: approval_not_found"));
    sites.here.approvals.record("p1", {"chain:x:1", scope, digest}, now_ms());
    LAPILLI_CHECK_EQ(renew(), std::string("yes"));
    LAPILLI_CHECK_EQ(renew(), std::string("requester_refused: approval_not_found"));
    sites.here.approvals.record("p1", {"chain:x:1", scope, digest}, now_ms());
    sites.permissions.revoked = true;
    LAPILLI_CHECK_EQ(renew(), std::string("reauthorization_rejected: workload_authentication_failed"));
    sites.here.node->stop();
    LAPILLI_CHECK(renew().starts_with("requester_unreachable"));
}

LAPILLI_TEST("a site that is away gets the request no more") {
    Pair sites;
    sites.there.node->stop();
    LAPILLI_CHECK_EQ(sites.here.ask("c-1", kDeploy), std::string("200 pending"));
    LAPILLI_CHECK_EQ(units(sites.here.site.ended("c-1")), std::string("peer-operation:failed:child-failed approve remote:failed:unreachable "));
}

LAPILLI_TEST("a peer without a link: over HTTPS, its steps read until the end") {
    Pair sites;
    sites.here.trust(sites.there, "");
    std::mutex mutex;
    std::vector<std::string> asked;
    int looks = 0;
    sites.here.https = [&](const lapilli::http::ClientRequest& request) {
        std::lock_guard lock(mutex);
        lapilli::http::ClientResponse out;
        out.status = 200;
        asked.push_back(request.method + " " + request.url);
        Json operation{{"id", "op-1"}, {"target", Json{{"kind", "service"}, {"code", "alpha"}}}, {"action", "deploy"}, {"source", "origin"}, {"status", "running"}};
        if (request.method == "POST") {
            out.status = 202;
        } else {
            ++looks;
            Json steps = Json::array({Json{{"step", "dirty_check"}, {"ok", true}, {"detail", ""}}});
            if (looks == 1) throw lapilli::http::FetchError(lapilli::http::FetchErrorKind::timeout, "slow");
            if (looks > 2) steps.push_back(Json{{"step", "build"}, {"ok", true}, {"detail", ""}});
            if (looks > 3) operation["status"] = "succeeded";
            operation["steps"] = steps;
        }
        out.body = lapilli::json::stringify(Json{{"operation", operation}});
        return out;
    };
    (void)sites.here.ask("c-1", kDeploy);
    const Json done = sites.here.site.ended("c-1");
    LAPILLI_CHECK_EQ(units(done), std::string("peer-operation approve remote dirty-check build "));
    LAPILLI_CHECK_EQ(done["data"]["id"], Json("op-1"));
    LAPILLI_CHECK_EQ(asked.front(), std::string("POST https://peer.test/api/v1/federation/operations"));

    sites.here.https = [](const lapilli::http::ClientRequest&) {
        lapilli::http::ClientResponse out;
        out.status = 409;
        out.body = R"({"error":"dirty_worktree"})";
        return out;
    };
    (void)sites.here.ask("c-2", kDeploy);
    LAPILLI_CHECK_EQ(units(sites.here.site.ended("c-2")), std::string("peer-operation:failed:child-failed approve remote:failed:refused "));
    LAPILLI_CHECK_EQ(sites.here.site.ended("c-2")["data"]["refusal"], Json("dirty_worktree"));
    sites.here.https = [](const lapilli::http::ClientRequest&) -> lapilli::http::ClientResponse { throw lapilli::http::FetchError(lapilli::http::FetchErrorKind::timeout, "slow"); };
    (void)sites.here.ask("c-3", kDeploy);
    LAPILLI_CHECK_EQ(units(sites.here.site.ended("c-3")), std::string("peer-operation:failed:child-failed approve remote:failed:unreachable "));
}

LAPILLI_TEST("a repository's main from the other site: whole, and only for who may have it") {
    Pair sites;
    // More than one piece.
    std::string large;
    while (large.size() < 1'500'000) large += lapilli::crypto::random_hex(32);
    sites.there.site.repos.push("large.txt", large);
    sites.there.site.catalog.set(Json{{"services", Json::array({Json{{"code", "alpha"}, {"name", "A"}, {"repo", "LUDIARS/Alpha"}, {"cwd", sites.there.site.repos.other}}})}});
    test::git(sites.there.site.repos.other, {"branch", "-f", "-M", "main"});
    const auto peer = *sites.here.peers.get("p1");
    const std::string file = sites.here.site.repos.dir.file("main.bundle");
    const auto got = sites.here.client_there->bundle(peer, "LUDIARS/Alpha", file);
    LAPILLI_CHECK_EQ(got->error.value_or("fine"), std::string("fine"));
    LAPILLI_CHECK(got->ok && !got->up_to_date && std::filesystem::file_size(file) > 512 * 1024);
    LAPILLI_CHECK(test::git(sites.here.site.repos.work, {"bundle", "list-heads", file}).find("refs/heads/main") != std::string::npos);
    LAPILLI_CHECK_EQ(sites.here.client_there->bundle(peer, "LUDIARS/Beta", file)->error.value_or(""), std::string("repository-not-found"));

    // Someone who may not have it; a name no one gave out; a file that is another service's.
    Json asked{{"ctx", Json{{"chain", "b-1"}, {"call", "1"}, {"unitLimit", 8}}}, {"grant", sites.grant("bundle", "repository:LUDIARS/Beta")}, {"repo", "LUDIARS/Alpha"}};
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteBundleCreate, asked), std::string("4 bundle_grant_required"));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteFileRead, Json{{"ref", "made-up"}, {"offset", 0}}), std::string("4 file_not_held"));
    const auto note = sites.there.files.hold("actio", file, nullptr);
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteFileRead, Json{{"ref", note.ref}, {"offset", 0}}), std::string("4 file_not_held"));
    const auto guarded = sites.there.files.hold("excubitor-a", file, nullptr, [](const std::string& grant) { return grant == "good" ? std::nullopt : std::optional<std::string>("bundle_grant_required"); });
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteFileRead, Json{{"ref", guarded.ref}, {"offset", 524288}, {"grant", "good"}}), std::string("4 file_not_opened"));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteFileRead, Json{{"ref", guarded.ref}, {"offset", 0}, {"grant", "bad"}}), std::string("4 bundle_grant_required"));
    LAPILLI_CHECK_EQ(sites.send(chain::kSiteFileRead, Json{{"ref", guarded.ref}, {"offset", 0}, {"grant", "good"}}), std::string("ok"));
}

#ifndef _WIN32
namespace {

/** Revisor's exchange folder at the asking site, and a building site that has the two tests it names. */
struct Building {
    Pair& sites;
    const std::string exchange;

    explicit Building(Pair& given) : sites(given), exchange(given.here.site.repos.dir.file("exchange")) {
        const std::string source = std::string(700'000, 'x') + "\n";
        Json request = parse(R"({"schema":"revisor.cloud-build.request/1","requestId":"run-1","headSha":"","shardId":"1of1","runId":"run","shard":{"index":0,"count":1},"nonce":"",
            "pullRequest":{"id":"pr","number":1,"repository":"LUDIARS/Example"},"tests":["build","unit"],"environment":{"os":"macos","arch":"","toolchain":{"name":"clang","version":"17"}},"inputs":[]})");
        request["headSha"] = std::string(40, 'a');
        request["nonce"] = std::string(32, 'b');
        request["environment"]["arch"] = rb::machine_arch();
        request["issuedAt"] = portus::iso_time(now_ms() - 1000);
        request["expiresAt"] = portus::iso_time(now_ms() + 600'000);
        request["inputs"].push_back(Json{{"path", "src/source.txt"}, {"size", source.size()}, {"sha256", lapilli::crypto::sha256_hex(source)}, {"gitBlob", std::string(40, 'c')}});
        auto& asking = sites.here.site.repos.dir;
        asking.write("exchange/requests/run-1.json", lapilli::json::stringify(request));
        asking.write("exchange/outbox/run-1/inputs/src/source.txt", source);

        auto& site = sites.there.site;
        const auto test = [](const char* name, const char* script) { return Json{{"name", name}, {"cwd", "src"}, {"command", "/bin/sh"}, {"args", Json::array({"-c", script})}, {"timeoutMs", 30000}}; };
        site.repos.dir.write("site.json", lapilli::json::stringify(Json{{"environment", request["environment"]},
                                                                        {"repositories", Json{{"LUDIARS/Example", Json::array({test("build", "wc -c < source.txt"), test("unit", "echo broken; exit 3")})}}}}));
        site.env.set("EXCUBITOR_REVISOR_BUILD_SITE_CONFIG", site.repos.dir.file("site.json"));
        site.env.set("EXCUBITOR_REVISOR_BUILD_STATE", site.repos.dir.file("builds"));
        std::filesystem::create_directory(site.repos.dir.file("builds"));
        site.catalog.set(Json{{"services", Json::array({Json{{"code", "revisor"}, {"name", "R"}, {"cwd", site.repos.dir.str()}}})}});
        rb::ExecutorDeps executor{&site.env, now_ms, [](int, const std::string&, const Json&) {}, true, rb::machine_arch()};
        site.execute.build = [executor](const ops::Job& job, const Json&) { return rb::execute_build(job, executor); };
    }
    Json dispatch() {
        rb::DispatchDeps deps;
        deps.peers = &sites.here.peers;
        deps.call = [](const fed::RemotePeer&, const fed::MeshClient::Call&) -> fed::PeerCallResult { throw std::runtime_error("nothing goes over HTTPS"); };
        deps.approvals = &sites.here.approvals;
        deps.now_ms = now_ms;
        deps.ingest = [](const std::string&, const std::string&, const std::string& directory) { return Json{{"classification", "failed"}, {"log", rb::read_build_file(directory + "/build.log", 1000)}}; };
        deps.request_linked = [this](const fed::RemotePeer& peer, const std::string& id, const std::string& body) { return sites.here.client_there->request_build(peer, id, body); };
        deps.read_linked = [this](const fed::RemotePeer& peer, const std::string& id) { return sites.here.client_there->read_build(peer, id); };
        return rb::dispatch_build({"run-1", exchange, "/", "p1", false}, deps);
    }
};

} // namespace

LAPILLI_TEST("a build for Revisor at the other site: its files there, its log back") {
    Pair sites;
    Building building(sites);
    LAPILLI_CHECK_EQ(building.dispatch()["status"], Json("accepted"));
    Json last;
    for (int i = 0; i < 500; ++i) {
        last = building.dispatch();
        if (last["status"] != "pending") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LAPILLI_CHECK_EQ(last["status"], Json("ingested"));
    LAPILLI_CHECK_EQ(last["verdict"]["log"], Json("700001\nbroken\n"));
    // The chain at the other site has a unit for each test, and the one that failed is no failure of the work.
    const std::string chain = lapilli::crypto::sha256_hex(rb::operation_id_of("run-1")).substr(0, 32);
    // In the order they ended.
    std::string seen;
    for (int i = 0; i < 500 && !seen.ends_with("revisor-build-run:succeeded "); ++i) {
        seen.clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto saved = sites.there.site.ledger->find({"excubitor-a", chain, "1"});
        if (!saved) continue;
        for (const auto& unit : saved->envelope.trace) seen += unit.name + (unit.key.empty() ? "" : "=" + unit.key) + ":" + std::string(portus::to_string(unit.status)) + " ";
    }
    LAPILLI_CHECK_EQ(seen, std::string("authorize:succeeded test=build:succeeded test=unit:failed tests:succeeded revisor-build-run:succeeded "));
}
#endif
