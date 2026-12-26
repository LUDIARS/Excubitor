// Domain: federation
// Stage 5g-2: requests to do something here (src/federation/operations/*.test.ts). What doing them looks like, step by
// step beside the Node backend, is native/tests/parity/operations-parity.mjs and mesh-parity.mjs.
#include "operations/accept.hpp"
#include "operations/concordia_site.hpp"
#include "operations/execute.hpp"
#include "operations/git_stash.hpp"
#include "operations/mesh_source.hpp"
#include "operations/reauthorize.hpp"
#include "operations/runner.hpp"
#include "operations/self_recovery.hpp"
#include "operations/supervisor_restart.hpp"
#include "support/mesh_fixture.hpp"

#include <lapilli/test/check.hpp>

#include <condition_variable>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

using namespace excubitor;
using namespace excubitor::operations;
namespace json = lapilli::json;

namespace {

Json catalog_json() {
    return json::parse(R"({"services":[
        {"code":"web","name":"Web","repo":"LUDIARS/Web","runtime":"node"},
        {"code":"off","name":"Off","disabled":true},
        {"code":"revisor","name":"Revisor"},
        {"code":"excubitor","name":"Excubitor","cwd":"/site/Excubitor","repo":"LUDIARS/Excubitor"},
        {"code":"concordia","name":"Concordia","port":17320},
        {"code":"excubitor-viewer-dmz","name":"ExView"}]})");
}

std::string flattened(const char* body) {
    const auto parsed = parse_request(json::parse(body));
    if (const auto* issues = std::get_if<Json>(&parsed)) return json::stringify(*issues);
    return json::stringify(std::get<Request>(parsed).json());
}

/** "action code", or the refusal. */
std::string checked(const char* body, const std::map<std::string, bool>& coverage = {}, const std::optional<std::string>& source = "origin") {
    const auto result = check_request(std::get<Request>(parse_request(json::parse(body))), catalog_json(), coverage, source);
    if (const auto* refused = std::get_if<Rejection>(&result)) return std::to_string(refused->status) + " " + refused->error;
    const auto& request = std::get<Request>(result);
    return request.action + " " + (request.target.self ? "self" : request.target.code);
}

local_control::ServiceAdapter supervisor_that(std::function<Json(const local_control::RequestInput&)> answer) {
    return local_control::ServiceAdapter([answer = std::move(answer)](const local_control::RequestInput& input, const local_control::ClientOptions&) { return answer(input); });
}

struct Queue : test::MeshFixture {
    OperationStore store{*database};
    Permits permits;
    SiteTokens tokens;
    update::WorkSlots slots;
    Json catalog = catalog_json();
    /** Read it only when the queue is idle or gone. */
    std::vector<std::string> done;
    std::mutex doing;
    std::function<Outcome(const Job&)> execute = [](const Job&) { return Outcome{}; };
    Denial renewed = "requester_refused: HTTP 404";
    std::optional<std::string> recovery_error;
    std::vector<std::string> recovered;
    int next = 0;

    std::unique_ptr<OperationRunner> runner() {
        RunnerDeps deps;
        deps.database = database.get();
        deps.store = &store;
        deps.permits = &permits;
        deps.site_tokens = &tokens;
        deps.execute = [this](const Job& job) {
            {
                std::lock_guard lock(doing);
                done.push_back(job.operation.id + " " + job.actor + " " + (job.requester ? job.requester->name : "nobody"));
            }
            return execute(job);
        };
        deps.recover_self = [this](Record& operation, const std::string& hash, const std::atomic<bool>&, update::Progress&) {
            recovered.push_back(operation.id + " " + hash);
            if (recovery_error) throw std::runtime_error(*recovery_error);
        };
        deps.slots = &slots;
        deps.occupies = [this](const Record& operation) { return occupancy_of(operation, catalog, "/site"); };
        deps.blocked_retry = std::chrono::milliseconds(20);
        deps.find_peer = [this](const std::string& id) { return peers->get(id); };
        deps.reauthorize = [this](const Record&) { return renewed; };
        deps.now_ms = [this] { return now; };
        deps.log = [](int, const std::string&, const Json&) {};
        deps.daily_retry = std::chrono::milliseconds(20);
        return std::make_unique<OperationRunner>(std::move(deps));
    }
    Record add(const std::string& id, const std::optional<std::string>& peer_id = std::nullopt, const std::string& action = "restart", const std::string& code = "web") {
        NewOperation given;
        given.id = id;
        given.requested_by = peer_id ? "b/excubitor" : "local";
        given.requester_peer_id = peer_id;
        given.target = {code == kSelfService, code};
        given.action = action;
        given.source = "origin";
        given.now_ms = now + next++;
        return store.create(given);
    }
    std::string state(const std::string& id) {
        const auto row = store.get(id);
        return row ? row->status + (row->error ? ": " + *row->error : "") : "none";
    }
    void run_all() {
        auto queue = runner();
        queue->start(std::nullopt);
        queue->idle();
    }
};

} // namespace

LAPILLI_TEST("requests: the shape, with zod's words for a wrong one") {
    LAPILLI_CHECK_EQ(flattened(R"({"target":{"kind":"service","code":"web"},"action":"update","more":1})"),
                     std::string(R"({"target":{"kind":"service","code":"web"},"action":"update"})"));
    LAPILLI_CHECK_EQ(flattened(R"({"target":{"kind":"excubitor","code":"x"},"action":"deploy"})"), std::string(R"({"target":{"kind":"excubitor"},"action":"deploy"})"));
    const Json parsed = json::parse(flattened(R"({"target":{"kind":"service","code":"web"},"action":"bootstrap","bootstrap":{"repository":"evil/Web"}})"));
    LAPILLI_CHECK(parsed.contains("fieldErrors") && parsed["fieldErrors"].contains("bootstrap"));
    const Json site = json::parse(flattened(R"({"target":{"kind":"service","code":"web"},"action":"concordia-federation-site","federation_site":{"hq_url":"wss://hq.test","site_id":"a","token":"t"}})"));
    LAPILLI_CHECK_EQ(json::stringify(site["formErrors"]), std::string(R"(["concordia-federation-site targets service concordia only"])"));
}

LAPILLI_TEST("requests: which repositories may be cloned, and where") {
    LAPILLI_CHECK(is_bootstrap_repository("LUDIARS/Actio"));
    for (const char* refused : {"evil/Actio", "LUDIARS/../x", "LUDIARS/a/b", "https://github.com/LUDIARS/Actio", "LUDIARS/", "ludiars/Actio "}) {
        LAPILLI_CHECK(!is_bootstrap_repository(refused));
    }
    LAPILLI_CHECK_EQ(bootstrap_checkout_name("LUDIARS/Actio"), std::string("Actio"));
    LAPILLI_CHECK(is_artifact_name("export-2026_01"));
    LAPILLI_CHECK(!is_artifact_name("../a") && !is_artifact_name("a.b") && !is_artifact_name("") && !is_artifact_name("a/b"));
}

LAPILLI_TEST("requests: what this node does and does not do") {
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"web"},"action":"restart"})"), std::string("restart web"));
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"web"},"action":"restart"})", {{"web", false}}), std::string("409 service_not_covered_by_this_node"));
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"off"},"action":"restart"})"), std::string("404 service_not_found"));
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"web"},"action":"restart"})", {}, std::nullopt), std::string("500 invalid_update_source_config"));
    // An update of a service that is not here yet is its first checkout, when the request says from where.
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"new"},"action":"deploy","bootstrap":{"repository":"LUDIARS/New"}})"), std::string("bootstrap new"));
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"web"},"action":"deploy","bootstrap":{"repository":"LUDIARS/Web"}})"), std::string("deploy web"));
    LAPILLI_CHECK_EQ(checked(R"({"target":{"kind":"service","code":"new"},"action":"deploy"})"), std::string("404 service_not_found"));

    test::FakeEnv env;
    LAPILLI_CHECK_EQ(update_source(env).value_or("?"), std::string("origin"));
    env.set("EXCUBITOR_UPDATE_SOURCE", "mesh");
    LAPILLI_CHECK_EQ(update_source(env).value_or("?"), std::string("mesh"));
    env.set("EXCUBITOR_UPDATE_SOURCE", "ftp");
    LAPILLI_CHECK(!update_source(env));

    LAPILLI_CHECK_EQ(self_checkout(catalog_json(), "/root").dir, std::string("/site/Excubitor"));
    LAPILLI_CHECK_EQ(self_checkout(json::parse(R"({"services":[]})"), "/root").dir, std::string("/root"));
}

LAPILLI_TEST("the queue: one at a time, in order, with the steps kept") {
    Queue queue;
    queue.add("one");
    queue.add("two");
    queue.add("three");
    queue.execute = [&queue](const Job& job) {
        LAPILLI_CHECK_EQ(queue.state(job.operation.id), std::string("running"));
        job.record({"fetch", true, "got it"});
        if (job.operation.id == "two") throw std::runtime_error("broken");
        if (job.operation.id == "three") return Outcome::failed_at({"build", false, "no"});
        return Outcome{};
    };
    queue.run_all();
    LAPILLI_CHECK_EQ(json::stringify(Json(queue.done)), std::string(R"(["one local nobody","two local nobody","three local nobody"])"));
    LAPILLI_CHECK_EQ(queue.state("one"), std::string("succeeded"));
    LAPILLI_CHECK_EQ(queue.state("two"), std::string("failed: unexpected: broken"));
    LAPILLI_CHECK_EQ(queue.state("three"), std::string("failed: build: no"));
    LAPILLI_CHECK_EQ(json::stringify(queue.store.get("one")->steps), std::string(R"([{"step":"fetch","ok":true,"detail":"got it"}])"));
    const auto recent = queue.store.recent(2);
    LAPILLI_CHECK_EQ(recent.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(recent.at(0).id, std::string("three"));
}

LAPILLI_TEST("the queue: other services side by side, the same one in turn, and Excubitor's own alone") {
    Queue queue;
    queue.add("web-1");
    queue.add("web-2");
    queue.add("concordia-1", std::nullopt, "restart", "concordia");
    queue.add("self", std::nullopt, "update", kSelfService);
    queue.add("revisor-1", std::nullopt, "restart", "revisor");
    std::mutex mutex;
    std::condition_variable changed;
    std::set<std::string> under_way;
    std::set<std::string> free;
    std::vector<std::string> seen;
    queue.execute = [&](const Job& job) {
        const std::string& id = job.operation.id;
        std::unique_lock lock(mutex);
        std::string beside;
        for (const auto& other : under_way) beside += " " + other;
        seen.push_back(id + ":" + beside);
        under_way.insert(id);
        changed.notify_all();
        changed.wait(lock, [&] { return free.contains(id); });
        under_way.erase(id);
        return Outcome{};
    };
    const auto wait_for = [&](const std::set<std::string>& wanted) {
        std::unique_lock lock(mutex);
        LAPILLI_CHECK(changed.wait_for(lock, std::chrono::seconds(20), [&] { return under_way == wanted; }));
    };
    const auto let = [&](const std::string& id) {
        std::lock_guard lock(mutex);
        free.insert(id);
        changed.notify_all();
    };
    auto runner = queue.runner();
    runner->start(std::nullopt);
    wait_for({"web-1", "concordia-1"});
    LAPILLI_CHECK_EQ(queue.state("web-2") + " " + queue.state("revisor-1"), std::string("queued queued"));
    let("web-1");
    wait_for({"web-2", "concordia-1"});
    let("web-2");
    let("concordia-1");
    wait_for({"self"});
    LAPILLI_CHECK_EQ(queue.state("revisor-1"), std::string("queued"));
    let("revisor-1");
    let("self");
    runner->idle();
    for (const char* id : {"web-1", "web-2", "concordia-1", "self", "revisor-1"}) LAPILLI_CHECK_EQ(queue.state(id), std::string("succeeded"));
    LAPILLI_CHECK_EQ(seen.back(), std::string("revisor-1:"));
}

LAPILLI_TEST("the queue: a place taken outside it is waited for, and what a chain left waiting does not run after a restart") {
    Queue queue;
    queue.add("web-1");
    {
        auto runner = queue.runner();
        auto place = queue.slots.take({{"service:web"}, false});
        LAPILLI_CHECK(place && !queue.slots.has_room({{"service:web"}, false}) && queue.slots.has_room({{"service:other"}, false}));
        LAPILLI_CHECK(!queue.slots.take({{}, true}));
        runner->start(std::nullopt);
        runner->idle();
        LAPILLI_CHECK_EQ(queue.state("web-1"), std::string("queued"));
        place.reset();
        for (int i = 0; i < 500 && queue.state("web-1") != "succeeded"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        LAPILLI_CHECK_EQ(queue.state("web-1"), std::string("succeeded"));
    }
    queue.add("asked");
    queue.store.set_meta("asked", Json{{kChainMeta, Json{{"service", "browser"}, {"chain", "c"}, {"call", "1"}}}});
    queue.run_all();
    LAPILLI_CHECK(queue.state("asked").starts_with("failed: interrupted"));
}

LAPILLI_TEST("work slots: two builds at once, and a wait for one ends when Excubitor stops") {
    update::WorkSlots slots;
    auto one = slots.build();
    const auto two = slots.build();
    std::atomic<bool> stopping{true};
    LAPILLI_CHECK(one && two && !slots.build(&stopping));
    one.reset();
    LAPILLI_CHECK(slots.build() != nullptr);
}

LAPILLI_TEST("the queue: a peer's request runs only with its permission") {
    Queue queue;
    queue.add_peer("p1");
    for (const char* id : {"good", "revoked", "late", "lost"}) queue.add(id, "p1");
    queue.permits.hold("good", queue.now + 1000, [] { return true; }, queue.now);
    queue.permits.hold("revoked", queue.now + 1000, [] { return false; }, queue.now);
    queue.permits.hold("late", queue.now, [] { return true; }, queue.now - 1000);
    queue.run_all();
    LAPILLI_CHECK_EQ(json::stringify(Json(queue.done)), std::string(R"(["good federation:b/excubitor 支社p1"])"));
    LAPILLI_CHECK(queue.state("revoked").starts_with("failed: "));
    LAPILLI_CHECK(queue.state("late").find("requester_refused: HTTP 404") != std::string::npos);
    LAPILLI_CHECK(queue.state("lost").find("requester_refused: HTTP 404") != std::string::npos);

    // With a new permission from the site that asked, the one that waited too long runs.
    queue.renewed = std::nullopt;
    queue.add("again", "p1");
    queue.run_all();
    LAPILLI_CHECK_EQ(queue.state("again"), std::string("succeeded"));
}

LAPILLI_TEST("the queue: a restart of Excubitor itself is judged by the next boot") {
    Queue queue;
    queue.add("self");
    queue.add("next");
    queue.execute = [&queue](const Job& job) {
        if (job.operation.id != "self") return Outcome{};
        queue.store.mark_restarting(job.operation.id, Json{{"expected_hash", "abc"}});
        return Outcome{true, std::nullopt};
    };
    queue.run_all();
    LAPILLI_CHECK_EQ(queue.state("self"), std::string("restarting"));
    LAPILLI_CHECK_EQ(queue.state("next"), std::string("queued"));

    queue.add("cut");
    queue.store.mark_running("cut", queue.now);
    {
        auto next = queue.runner();
        next->start("abc");
        next->idle();
    }
    LAPILLI_CHECK_EQ(queue.state("self"), std::string("succeeded"));
    LAPILLI_CHECK_EQ(json::stringify(Json(queue.recovered)), std::string(R"(["self abc"])"));
    LAPILLI_CHECK(queue.state("cut").starts_with("failed: "));
    LAPILLI_CHECK_EQ(queue.state("next"), std::string("succeeded"));

    // Another commit than the one that was built, or a recovery that did not end well.
    for (const auto& [id, hash, error] : {std::tuple("wrong", "other", ""), std::tuple("stuck", "abc", "timed out")}) {
        queue.add(id);
        queue.store.mark_restarting(id, Json{{"expected_hash", "abc"}});
        queue.recovery_error = *error == '\0' ? std::nullopt : std::optional<std::string>(error);
        auto next = queue.runner();
        next->start(std::string(hash));
        next->idle();
        LAPILLI_CHECK(queue.state(id).starts_with("failed: "));
    }
    LAPILLI_CHECK(queue.state("stuck").find("timed out") != std::string::npos);
}

LAPILLI_TEST("the queue: it stops without waiting for what is still running") {
    Queue queue;
    queue.add("long");
    std::atomic<bool> release{false};
    std::atomic<bool> running{false};
    queue.execute = [&](const Job&) {
        running = true;
        while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return Outcome{};
    };
    auto runner = queue.runner();
    runner->start(std::nullopt);
    while (!running) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    LAPILLI_CHECK(!runner->stop(std::chrono::milliseconds(5)));
    release = true;
    LAPILLI_CHECK(runner->stop(std::chrono::seconds(20)));
}

LAPILLI_TEST("permissions: an administrator's request gets a new token once, for exactly the same thing") {
    Approvals approvals;
    const ApprovedScope sent{"op", {"restart", "service:web"}, std::string(64, 'a')};
    approvals.record("p1", sent, 1000);
    LAPILLI_CHECK(!approvals.take("p2", sent, 2000));
    LAPILLI_CHECK(!approvals.take("p1", {"op", {"deploy", "service:web"}, sent.request_digest}, 2000));
    LAPILLI_CHECK(!approvals.take("p1", {"op", sent.scope, std::string(64, 'b')}, 2000));
    LAPILLI_CHECK(approvals.take("p1", sent, 2000));
    LAPILLI_CHECK(!approvals.take("p1", sent, 2000));
    approvals.record("p1", sent, 1000);
    LAPILLI_CHECK(!approvals.take("p1", sent, 1000 + 25LL * 3600 * 1000));

    SiteTokens tokens;
    tokens.hold("op", "secret");
    LAPILLI_CHECK_EQ(tokens.take("op").value_or(""), std::string("secret"));
    LAPILLI_CHECK(!tokens.take("op"));
}

LAPILLI_TEST("permissions: asking the other site for a new token") {
    test::MeshFixture mesh;
    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"}})");
    mesh.add_peer("p1");
    const auto client = mesh.client();
    federation::InboundAuth auth({&mesh.env, mesh.peers.get(), &client, mesh.database.get(), [] { return std::string("own-token"); }, [&mesh] { return mesh.now; }});
    const ReauthorizeDeps deps{&mesh.env, mesh.peers.get(), &client, &auth, [&mesh] { return mesh.now; }};
    Record operation;
    operation.id = "op 1";
    operation.requester_peer_id = "p1";
    operation.target.code = "web";
    operation.action = "restart";
    operation.meta[kRequestDigestMeta] = std::string(64, 'a');
    const ApprovedScope approved{operation.id, scope_of(operation.target, operation.action), std::string(64, 'a')};
    ApprovedScope signed_for = approved;
    std::string subject = "b/excubitor";
    mesh.claims = test::mesh_claims(json::parse(R"([{"action":"operation:restart","resource":"service:web"}])"));
    mesh.peer = [&](const lapilli::http::ClientRequest& request) {
        LAPILLI_CHECK(request.url.ends_with(kReauthorizePath));
        const auto asked = parse_reauthorization(json::parse(request.body));
        LAPILLI_CHECK(asked && *asked == approved);
        auto target = execution_target(signed_for);
        target.timestamp = mesh.now;
        target.nonce = federation::new_nonce();
        Json headers = Json::object();
        for (const auto& [name, value] : federation::proof_headers(test::mesh_private_key(), subject, "a/excubitor", "cr-token", target)) headers[name] = value;
        return test::MeshFixture::answer(200, json::stringify(Json{{"headers", headers}}));
    };
    LAPILLI_CHECK_EQ(reauthorize_queued(operation, deps).value_or("may run"), std::string("may run"));
    // Signed for something else, by someone else, or with the grant gone.
    signed_for.scope.action = "deploy";
    LAPILLI_CHECK(reauthorize_queued(operation, deps).value_or("").starts_with("reauthorization_rejected: "));
    signed_for = approved;
    subject = "c/excubitor";
    LAPILLI_CHECK(reauthorize_queued(operation, deps).value_or("").starts_with("reauthorization_rejected: "));
    subject = "b/excubitor";
    mesh.claims = test::mesh_claims(json::parse(R"([{"action":"operation:restart","resource":"service:other"}])"));
    LAPILLI_CHECK_EQ(reauthorize_queued(operation, deps).value_or(""), std::string("operation_grant_revoked"));
    mesh.peer = [](const lapilli::http::ClientRequest&) { return test::MeshFixture::answer(404, R"({"error":"approval_not_found"})"); };
    LAPILLI_CHECK_EQ(reauthorize_queued(operation, deps).value_or(""), std::string("requester_refused: HTTP 404 approval_not_found"));
    operation.meta = Json::object();
    LAPILLI_CHECK_EQ(reauthorize_queued(operation, deps).value_or(""), std::string("reauthorization_scope_unknown"));

    LAPILLI_CHECK(!parse_reauthorization(json::parse(R"({"operation_id":"a","action":"b","resource":"c","request_digest":"short"})")));
    LAPILLI_CHECK(!parse_reauthorization(Json(nullptr)));
}

LAPILLI_TEST("Concordia's site: written on this machine only, and its token never told") {
    test::MeshFixture mesh;
    SiteTokens tokens;
    const auto client = mesh.client();
    mesh.write_policy(R"({},"concordia":{"audience":"a/concordia"})");
    std::vector<lapilli::http::ClientRequest> asked;
    int status = 200;
    ConcordiaSiteDeps deps{&mesh.env, &client, &tokens, [&mesh] { return mesh.now; }, [&](const lapilli::http::ClientRequest& request) {
                               asked.push_back(request);
                               return test::MeshFixture::answer(status, "the token NEVER was refused");
                           }};
    std::vector<StepResult> steps;
    Job job;
    job.operation.id = "op";
    job.operation.target.code = "concordia";
    job.operation.action = kConcordiaSiteAction;
    job.operation.meta["federation_site"] = Json{{"hq_url", "wss://hq.test"}, {"site_id", "site-a"}};
    job.record = [&steps](const StepResult& step) { steps.push_back(step); };
    const Json catalog = catalog_json();
    const Json service = catalog["services"][4];

    // A restart between accepting and running it loses the token: nothing is asked.
    LAPILLI_CHECK(set_concordia_site(job, &service, deps).error.has_value());
    LAPILLI_CHECK(asked.empty());
    tokens.hold("op", "NEVER");
    status = 400;
    const Outcome refused = set_concordia_site(job, &service, deps);
    LAPILLI_CHECK(refused.error.has_value());
    LAPILLI_CHECK(refused.error->find("NEVER") == std::string::npos);
    for (const auto& step : steps) LAPILLI_CHECK(step.detail.find("NEVER") == std::string::npos);
    for (const auto& request : asked) LAPILLI_CHECK(request.url.starts_with("http://127.0.0.1:17320/"));
    tokens.hold("op", "NEVER");
    Json without_port = service;
    without_port.erase("port");
    LAPILLI_CHECK(set_concordia_site(job, &without_port, deps).error.has_value());
}

LAPILLI_TEST("the mesh as a source: names, hashes and the approved file") {
    LAPILLI_CHECK(is_repository_name("LUDIARS/Web") && !is_repository_name("LUDIARS") && !is_repository_name("a/b/c") && !is_repository_name("a/b c"));
    LAPILLI_CHECK(is_commit_hash("0123abc") && !is_commit_hash("0123ab") && !is_commit_hash("--upload-pack") && !is_commit_hash("0123ABC"));

    test::MeshFixture mesh;
    mesh.write_policy("{}");
    mesh.dir.write("a.bundle", "bytes");
    const auto why = [&mesh] {
        try {
            require_approved_bundle(mesh.env, "LUDIARS/Web", mesh.dir.file("a.bundle"));
            return std::string("approved");
        } catch (const std::exception& error) {
            return std::string(error.what());
        }
    };
    const auto approve = [&mesh](const std::string& digest) {
        Json policy = json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(mesh.dir.file("mesh.json")), 1u << 20));
        policy["artifacts"] = Json{{"LUDIARS/Web", digest}};
        mesh.dir.write("mesh.json", json::stringify(policy));
    };
    LAPILLI_CHECK_EQ(why(), std::string("mesh_artifact_not_approved"));
    approve(std::string(64, 'b'));
    LAPILLI_CHECK_EQ(why(), std::string("mesh_artifact_digest_mismatch"));
    approve(lapilli::crypto::sha256_hex("bytes"));
    LAPILLI_CHECK_EQ(why(), std::string("approved"));

    // Only main comes this way, and nothing is fetched for another branch.
    MeshSourceDeps deps;
    deps.download = [](const federation::RemotePeer&, const std::string&, const std::string&) -> federation::MeshClient::Download { throw std::runtime_error("asked"); };
    const auto steps = fast_forward_from_mesh({}, "LUDIARS/Web", mesh.dir.str(), "topic", deps, update::Progress::none());
    LAPILLI_CHECK_EQ(steps.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(steps.at(0).step, std::string("mesh_branch"));
}

LAPILLI_TEST("after a self-update: the supervisor once, then the viewer once") {
    Queue queue;
    const supervisor::SupervisorGeneration old{10, "old"};
    const supervisor::SupervisorGeneration fresh{20, "new"};
    supervisor::SupervisorGeneration current = old;
    std::vector<std::string> done;
    bool refuse = false;
    bool viewer_runs = true;
    const auto control = supervisor_that([&](const local_control::RequestInput& input) {
        if (input.target.kind == local_control::Target::Kind::excubitor) {
            return json::parse(R"({"ok":true,"payload":{"kind":"excubitor-status","state":"running","pid":77}})");
        }
        if (input.action == "restart") {
            done.push_back("viewer");
            return json::parse(R"({"ok":true,"payload":{"kind":"control-result","value":{"ok":true,"stdout":"","stderr":"","exit_code":0,"command":""}}})");
        }
        return json::parse(std::string(R"({"ok":true,"payload":{"kind":"service-status","state":"x","running":)") + (viewer_runs ? "true}}" : "false}}"));
    });
    RecoveryDeps deps;
    deps.catalog = [] { return std::make_shared<const Json>(catalog_json()); };
    deps.store = &queue.store;
    deps.control = &control;
    deps.own_pid = 77;
    deps.generation = [&](const std::string&) { return current; };
    deps.version = [&](const std::string&) { return std::optional(supervisor::SupervisorVersion{current, "hash"}); };
    deps.plan = [](const supervisor::SupervisorGeneration&) { return RestartCommand{"restart-it", {}}; };
    deps.restart = [&](const RestartCommand&) {
        done.push_back("supervisor after " + queue.store.get("self")->meta["service_recovery"]["phase"].get<std::string>());
        if (refuse) throw std::runtime_error("OS refused restart");
        current = fresh;
    };
    deps.timeout = std::chrono::milliseconds(200);
    deps.poll = std::chrono::milliseconds(1);
    const std::atomic<bool> stopping{false};
    const auto recover = [&](const char* phase) {
        done.clear();
        const auto row = queue.store.get("self");
        Record operation = row ? *row : queue.add("self");
        operation.meta = Json{{"expected_hash", "hash"}};
        if (phase != nullptr) operation.meta["service_recovery"] = Json{{"old", Json{{"pid", 10}, {"started_at", "old"}}}, {"phase", phase}};
        try {
            recover_self(operation, "hash", stopping, deps);
            return operation.meta["service_recovery"]["phase"].get<std::string>() + " " + json::stringify(Json(done));
        } catch (const std::exception& error) {
            return std::string(error.what()) + " " + json::stringify(Json(done));
        }
    };
    LAPILLI_CHECK_EQ(recover(nullptr), std::string(R"(viewer-verified ["supervisor after supervisor-issued","viewer"])"));
    // Nobody knows how the restart ended: it is not asked for again.
    LAPILLI_CHECK_EQ(recover("supervisor-issued"), std::string(R"(viewer-verified ["viewer"])"));
    LAPILLI_CHECK_EQ(recover("viewer-issued"), std::string("ExView restart result is unknown; inspect service state before retrying []"));
    LAPILLI_CHECK_EQ(recover("viewer-verified"), std::string("viewer-verified []"));
    viewer_runs = false;
    LAPILLI_CHECK_EQ(recover("supervisor-verified"), std::string("viewer-verified []"));
    current = old;
    refuse = true;
    LAPILLI_CHECK_EQ(recover(nullptr), std::string(R"(OS refused restart ["supervisor after supervisor-issued"])"));
    LAPILLI_CHECK(recover("supervisor-issued").starts_with("Supervisor recovery verification timed out"));
}

LAPILLI_TEST("restarting the supervisor: only the unit that runs exactly this one") {
    const std::string script = windows_restart_script("Excubitor", 42);
    LAPILLI_CHECK(script.find("42") != std::string::npos);
    for (const char* name : {"Excubitor'; calc; '", "", "../x"}) {
        bool refused = false;
        try {
            (void)windows_restart_script(name, 42);
        } catch (const std::exception&) {
            refused = true;
        }
        LAPILLI_CHECK(refused);
    }

    test::FakeEnv env;
    RestartContext context;
    context.env = &env;
    context.platform = local_control::Platform::linux_os;
    context.home = "/home/me";
    context.run = [](const std::string&, const std::vector<std::string>&) -> std::string { throw std::runtime_error("no such unit"); };
    context.read_file = [](const std::string&) { return std::nullopt; };
    bool refused = false;
    try {
        (void)plan_supervisor_restart({10, "x"}, context);
    } catch (const std::exception&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
}
