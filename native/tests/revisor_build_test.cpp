// Domain: federation
// Stage 5g-2: builds for Revisor on another operating system (src/revisor-build/dispatch.test.ts), and the routes for
// peers' requests. The digests and paths were taken from Revisor's own src/cloud-build/*.mjs.
#include "backend/operation_routes.hpp"
#include "revisor_build/dispatch.hpp"
#include "revisor_build/exchange.hpp"
#include "support/mesh_fixture.hpp"

#include <lapilli/test/check.hpp>

using namespace excubitor;
using namespace excubitor::revisor_build;
namespace json = lapilli::json;

namespace {

constexpr long long kIssued = 1767312000000;

Json request_json(const std::string& os = "macos") {
    Json request = json::parse(R"({"schema":"revisor.cloud-build.request/1","requestId":"pr-head-run-1of1","headSha":"","shardId":"1of1","runId":"run",
        "shard":{"index":0,"count":1},"nonce":"","pullRequest":{"id":"pr","number":1,"repository":"LUDIARS/Example"},"tests":["build"],
        "environment":{"os":"","arch":"arm64","toolchain":{"name":"clang","version":"17"}},
        "issuedAt":"2026-01-02T00:00:00.000Z","expiresAt":"2026-01-02T00:10:00.000Z","inputs":[]})");
    request["headSha"] = std::string(40, 'a');
    request["nonce"] = std::string(32, 'b');
    request["environment"]["os"] = os;
    request["inputs"].push_back(Json{{"path", "source.txt"}, {"size", 13}, {"sha256", lapilli::crypto::sha256_hex("build source\n")}, {"gitBlob", std::string(40, 'c')}});
    return request;
}

std::string code_of(const std::function<void()>& work) {
    try {
        work();
        return "ok";
    } catch (const std::exception& error) {
        return error.what();
    }
}

struct Exchange : test::MeshFixture {
    operations::Approvals approvals;
    std::vector<std::string> asked;
    federation::PeerCallResult answered;
    Json verdict = Json{{"classification", "passed"}};

    Exchange() {
        now = kIssued + 1;
        add_peer("macos");
        answered.error = "timeout";
        put();
    }
    void put(const std::string& os = "macos") {
        dir.write("x/requests/pr-head-run-1of1.json", json::stringify(request_json(os)));
        dir.write("x/outbox/pr-head-run-1of1/inputs/source.txt", "build source\n");
    }
    Json dispatch(bool reconcile_only = false, std::optional<std::string> peer_id = "macos") {
        const DispatchDeps deps{peers.get(),
                                [this](const federation::RemotePeer& peer, const federation::MeshClient::Call& call) {
                                    asked.push_back(call.method + " " + peer.id + " " + call.path);
                                    return answered;
                                },
                                &approvals, [this] { return now; }, [this](const std::string&, const std::string&, const std::string&) { return verdict; }};
        return dispatch_build({"pr-head-run-1of1", dir.file("x"), dir.str(), std::move(peer_id), reconcile_only}, deps);
    }
};

} // namespace

LAPILLI_TEST("a build's digest is the one Revisor takes") {
    Json document = json::parse(R"({"schema":"revisor.cloud-build.request/1","id":"build-1","repository":"LUDIARS/Alpha","head_sha":"","shard_id":"s1",
        "nonce":"","issued_at":"2026-01-02T00:00:00.000Z","expires_at":"2026-01-02T01:00:00.000Z","b":{"z":1,"a":[1.5,null,true,"日本\u0001\""]}})");
    document["head_sha"] = std::string(40, 'a');
    document["nonce"] = std::string(32, 'n');
    const std::string start = R"({"b":{"a":[1.5,null,true,"日本\u0001\""],"z":1},"expires_at":)";
    LAPILLI_CHECK(canonical_json(document).starts_with(start));
    LAPILLI_CHECK_EQ(digest_of(document), std::string("75e288e92472a6e95212a2a8aaa655f5a6c624fa76cf0e8a08b12b138ed8247e"));
}

LAPILLI_TEST("a build's files: inside the repository, and nothing secret") {
    LAPILLI_CHECK_EQ(normalize_input_path("a/b.txt"), std::string("a/b.txt"));
    LAPILLI_CHECK_EQ(normalize_input_path("a\\b"), std::string("a/b"));
    LAPILLI_CHECK_EQ(normalize_input_path("日本.txt"), std::string("日本.txt"));
    LAPILLI_CHECK_EQ(normalize_input_path("secrets/x"), std::string("secrets/x"));
    for (const char* refused : {"", "./a", "../a", "/a", "C:/a", "a/../b", "a//b", "a/", ".env", "a/.env.local", "x.sqlite", "x.db", ".git/config", "id_rsa", "k.pem", "a:b", "a/credentials.json"}) {
        LAPILLI_CHECK_EQ(code_of([&] { (void)normalize_input_path(refused); }), std::string("invalid_build_input_path"));
    }
    // Names that would be something else on another system.
    for (const char* path : {"con", "a/NUL.txt", "a.", "a<b"}) {
        Json document = request_json();
        document["inputs"][0]["path"] = path;
        LAPILLI_CHECK_EQ(code_of([&] { check_manifest(parse_build_request(document)); }), std::string("invalid_build_input_path"));
    }
    Json twice = request_json();
    Json again = twice["inputs"][0];
    again["path"] = "SOURCE.txt";
    twice["inputs"].push_back(again);
    LAPILLI_CHECK_EQ(code_of([&] { check_manifest(parse_build_request(twice)); }), std::string("invalid_build_input_path"));
    LAPILLI_CHECK_EQ(code_of([] { check_manifest(parse_build_request(request_json())); }), std::string("ok"));
}

LAPILLI_TEST("a build's request: its shape and its machine") {
    LAPILLI_CHECK(is_request_id("pr-1.a_b") && !is_request_id(".a") && !is_request_id("a/b") && !is_request_id("") && !is_request_id(std::string(121, 'a')));
    Json extra = request_json();
    extra["more"] = 1;
    LAPILLI_CHECK(code_of([&] { (void)parse_build_request(extra); }).starts_with("invalid_build_request"));
    Json undated = request_json();
    undated["expiresAt"] = "soon";
    LAPILLI_CHECK(code_of([&] { (void)parse_build_request(undated); }).starts_with("invalid_build_request"));

    const Json wanted = request_json()["environment"];
    Json here = wanted;
    here["toolchain"]["name"] = "Clang";
    here["cmake"] = "4.0";
    LAPILLI_CHECK(environment_fits(wanted, here));
    here["toolchain"]["version"] = "18";
    LAPILLI_CHECK(!environment_fits(wanted, here));

    const auto refusal = [](const std::string& os, long long now, bool peer) { return refusal_to_send(parse_build_request(request_json(os)), now, peer).value_or("send"); };
    LAPILLI_CHECK_EQ(refusal("macos", kIssued, true), std::string("send"));
    LAPILLI_CHECK_EQ(refusal("macos", kIssued, false), std::string("macos_peer_not_configured"));
    LAPILLI_CHECK_EQ(refusal("linux", kIssued, true), std::string("codex_cloud_transport_unavailable"));
    LAPILLI_CHECK_EQ(refusal("windows", kIssued, true), std::string("unsupported_os"));
    LAPILLI_CHECK_EQ(refusal("macos", kIssued + 600'000, true), std::string("request_expired"));
}

LAPILLI_TEST("sending a build: once, to one peer") {
    Exchange exchange;
    LAPILLI_CHECK(exchange.dispatch(true)["status"] != Json("passed"));
    LAPILLI_CHECK(exchange.asked.empty());
    // Nobody knows whether it arrived: from now on only the result is asked for, and only there.
    const Json sent = exchange.dispatch();
    LAPILLI_CHECK_EQ(exchange.asked.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(exchange.asked.at(0), std::string("POST macos ") + kBuildPath);
    LAPILLI_CHECK(sent.contains("status"));
    exchange.add_peer("other", "other-token", "https://other.test/");
    (void)exchange.dispatch(false, "other");
    LAPILLI_CHECK_EQ(exchange.asked.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(exchange.asked.at(1), std::string("GET macos ") + kBuildPath + "/" + operation_id_of("pr-head-run-1of1"));

    Exchange linux_build;
    linux_build.put("linux");
    LAPILLI_CHECK(json::stringify(linux_build.dispatch()).find("codex_cloud_transport_unavailable") != std::string::npos);
    LAPILLI_CHECK(linux_build.asked.empty());

    Exchange changed;
    changed.dir.write("x/outbox/pr-head-run-1of1/inputs/source.txt", "other source\n");
    LAPILLI_CHECK(code_of([&] { (void)changed.dispatch(); }) != "ok");
    LAPILLI_CHECK(changed.asked.empty());
}

LAPILLI_TEST("a build's files on the way: as announced, or not at all") {
    test::TempDir dir;
    LAPILLI_CHECK_EQ(decode_bytes("YWJj", 3), std::string("abc"));
    for (const char* wrong : {"YWJ", "YWJj\n", "YW-j", "YWJ=x"}) LAPILLI_CHECK(code_of([&] { (void)decode_bytes(wrong, 100); }) != "ok");
    LAPILLI_CHECK(code_of([] { (void)decode_bytes("YWJj", 2); }) != "ok");
    write_new_file(dir.file("a"), "1");
    LAPILLI_CHECK(code_of([&] { write_new_file(dir.file("a"), "2"); }) != "ok");
    LAPILLI_CHECK_EQ(read_build_file(dir.file("a"), 10), std::string("1"));
    const std::string digest(64, 'd');
    LAPILLI_CHECK(claim_dispatch(dir.str(), "r", {"p1", digest}));
    LAPILLI_CHECK(!claim_dispatch(dir.str(), "r", {"p2", digest}));
    LAPILLI_CHECK_EQ(read_receipt(dir.str(), "r")->peer_id, std::string("p1"));
}

LAPILLI_TEST("peers' requests: what the shared token does not open") {
    test::MeshFixture mesh;
    backend::CatalogState catalog;
    catalog.set(json::parse(R"({"services":[{"code":"web","name":"Web","repo":"LUDIARS/Web"}]})"));
    operations::OperationStore store(*mesh.database);
    operations::Permits permits;
    operations::SiteTokens tokens;
    operations::RunnerDeps runner_deps;
    operations::OperationRunner runner(runner_deps);
    int id = 0;
    backend::OperationRoutesDeps deps;
    deps.env = &mesh.env;
    deps.catalog = &catalog;
    deps.store = &store;
    deps.now_ms = [&mesh] { return mesh.now; };
    deps.accept.env = &mesh.env;
    deps.accept.database = mesh.database.get();
    deps.accept.store = &store;
    deps.accept.runner = &runner;
    deps.accept.permits = &permits;
    deps.accept.site_tokens = &tokens;
    deps.accept.new_id = [&id] { return "op-" + std::to_string(++id); };
    deps.accept.now_ms = deps.now_ms;
    const auto caller = [&mesh](const std::string& mode) {
        federation::Caller out;
        out.peer_id = "p1";
        out.peer_name = "支社";
        out.auth_mode = mode;
        out.subject = "b/excubitor";
        out.audience = "a/excubitor";
        out.expires_at = mesh.now + 1000;
        out.grants.push_back({"operation:restart", "service:web", {}});
        return out;
    };
    const auto ask = [&deps](const federation::Caller& by, const std::string& method, const std::string& path, const std::string& body = {}) {
        backend::LocalRequest request;
        request.method = method;
        request.target = path;
        request.path = path.substr(0, path.find('?'));
        if (request.path != path) request.query = path.substr(request.path.size() + 1);
        request.headers = {{"Content-Type", "application/json"}};
        request.body = body;
        const auto response = backend::answer_peer_operation(deps, by, request);
        return response ? std::to_string(response->status) + " " + response->body : std::string("not one of them");
    };
    const std::string path = "/api/v1/federation/operations";
    const std::string restart = R"({"target":{"kind":"service","code":"web"},"action":"restart"})";
    const std::string deploy = R"({"target":{"kind":"service","code":"web"},"action":"deploy"})";
    LAPILLI_CHECK(ask(caller("legacy-monitor"), "POST", path, restart).starts_with("403 "));
    LAPILLI_CHECK(ask(caller("cr-v1"), "POST", path, deploy).starts_with("403 "));
    LAPILLI_CHECK(ask(caller("cr-v1"), "POST", path, "{").starts_with("400 "));
    LAPILLI_CHECK(ask(caller("cr-v1"), "POST", path, restart).starts_with("202 "));
    const auto row = store.get("op-1");
    LAPILLI_CHECK(row && row->requested_by == "b/excubitor" && row->requester_peer_id == "p1" && row->status == "queued");
    LAPILLI_CHECK_EQ(row->meta["request_digest"].get<std::string>(), lapilli::crypto::sha256_hex(restart));
    LAPILLI_CHECK(ask(caller("legacy-monitor"), "GET", "/api/v1/federation/git/bundle?repo=LUDIARS/Web").starts_with("403 "));
    LAPILLI_CHECK_EQ(ask(caller("cr-v1"), "GET", "/api/v1/federation/other"), std::string("not one of them"));
}
