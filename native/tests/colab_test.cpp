// Domain: compute
// Stage 6e: the Colab job of a site (src/colab/runner.test.ts, routes.test.ts and the contracts C-39 to C-43), with a made-up
// `colab` command. The same against the Node version: tests/parity/colab-parity.mjs.
#include "backend/colab_routes.hpp"
#include "colab/files.hpp"
#include "db/excubitor_schema.hpp"
#include "support/mesh_fixture.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

using namespace excubitor;
using namespace excubitor::colab;
namespace json = lapilli::json;

namespace {

const std::string kSource = "print(1)\n";
const std::string kOutput = "model";
const std::string kRevision(40, '1');

/** Google's command as the runner sees it. */
struct FakeColab {
    std::mutex mutex;
    std::vector<std::string> commands;
    std::string session;
    bool signed_in = true;
    bool allocates = true;
    /** exec ends only when it is told to. */
    bool endless = false;
    int exit_code = 0;
    std::string made = kOutput;
    std::string exec_env;

    CommandResult run(const Command& command) {
        const bool own = command.args[2] == "--config";
        const std::string name = command.args[own ? 4 : 2];
        CommandResult result;
        {
            std::lock_guard lock(mutex);
            commands.push_back(name);
            result.ok = signed_in;
            if (name == "new") {
                result.ok = allocates;
                if (allocates) session = command.args[6];
            }
            if (name == "stop") session.clear();
            if (name == "sessions") {
                result.stdout_text = session.empty() ? "[colab] No active sessions found on server."
                                                     : "[" + session + "] endpoint-1 | Hardware: T4 | Shape: Standard | Variant: GPU";
            }
            if (name == "exec") exec_env = command.args[10];
            if (name == "download") download(command.args[7], command.args[8]);
        }
        if (name == "exec" && endless) {
            while (!command.signal.aborted(epoch_ms())) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            result.ok = false;
        }
        return result;
    }
    void download(const std::string& name, const std::string& file) const {
        const Json report{{"version", 1}, {"attemptId", "attempt-1"}, {"sourceRevision", kRevision}, {"exitCode", exit_code},
                          {"tests", {{"total", 1}, {"failed", 0}, {"skipped", 0}}},
                          {"checkpoints", Json::array({Json{{"name", "model.bin"}, {"bytes", kOutput.size()}, {"sha256", lapilli::crypto::sha256_hex(kOutput)}}})}};
        lapilli::fs::write_file(lapilli::fs::from_utf8(file), name == "content/cc-result.json" ? json::stringify(report) : made);
    }
    static long long epoch_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    std::vector<std::string> seen() {
        std::lock_guard lock(mutex);
        return commands;
    }
    long long count(const std::string& name) {
        const auto all = seen();
        return std::count(all.begin(), all.end(), name);
    }
};

struct Site {
    test::TempDir dir;
    std::string root;
    std::unique_ptr<db::SharedDatabase> database;
    FakeColab colab;
    Json settings;
    bool allow_launch = true;
    std::unique_ptr<backend::Colab> service;
    std::unique_ptr<federation::MeshNode> node;

    Site() {
        {
            db::Database created(dir.file("excubitor.sqlite"), true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(dir.file("excubitor.sqlite"));
        const auto jobs = lapilli::fs::from_utf8(dir.file("jobs"));
        std::filesystem::create_directories(jobs);
        std::filesystem::permissions(jobs, std::filesystem::perms::owner_all);
        root = lapilli::fs::to_utf8(std::filesystem::canonical(jobs));
        const std::string program = dir.file("registered.py");
        lapilli::fs::write_file(lapilli::fs::from_utf8(program), kSource);
        settings = Json{{"colab", {{"enabled", true}, {"cliPath", program}, {"jobRoot", root}, {"osUser", "owner"}, {"ownerId", "owner"}, {"hqPeerId", "hq"},
                                   {"maxRuntimeSeconds", 60},
                                   {"programs", {{"train", {{"path", program}, {"sourceRevision", kRevision}, {"sha256", lapilli::crypto::sha256_hex(kSource)},
                                                            {"gpu", "T4"}, {"outputs", Json::array({"model.bin"})}}}}}}}};
        open();
    }
    ~Site() { close(); }
    void open() {
        backend::ColabOptions options;
        options.database = database.get();
        options.settings = settings;
        options.run = [this](const Command& command) { return colab.run(command); };
        options.allow_launch = [this] { return allow_launch; };
        options.now_ms = FakeColab::epoch_ms;
        options.new_id = [] { return std::string("11111111-2222-4333-8444-555555555555"); };
        options.log = [](int, const std::string&, const Json&) {};
        service = std::make_unique<backend::Colab>(std::move(options));
    }
    void close() {
        if (service) (void)service->stop(std::chrono::seconds(5));
        service.reset();
    }

    static Json request(const std::string& key = "attempt-1") {
        return Json{{"idempotencyKey", key}, {"ownerId", "owner"}, {"ownerStart", true}, {"programId", "train"}, {"sourceRevision", kRevision},
                    {"programSha256", lapilli::crypto::sha256_hex(kSource)}, {"gpu", "T4"}, {"deadlineAt", FakeColab::epoch_ms() + 120'000},
                    {"code", "public"}, {"data", "non_confidential"}};
    }
    static federation::Caller hq(const std::string& action) {
        federation::Caller caller;
        caller.peer_id = "hq";
        caller.auth_mode = "cr-v1";
        caller.expires_at = FakeColab::epoch_ms() + 50'000;
        federation::MeshGrant grant;
        grant.action = action;
        grant.resource = kResource;
        caller.grants.push_back(grant);
        return caller;
    }
    /** As the head office asks: "<status> <error or phase/outcome>". */
    std::string ask(const std::string& method, const std::string& suffix, const Json& body = Json(), const std::string& action = {}) {
        backend::LocalRequest request;
        request.method = method;
        request.path = request.target = kMeshJobs + suffix;
        if (!body.is_null()) request.body = json::stringify(body);
        const auto route = mesh_route(method, request.path);
        if (route.action == nullptr) return "none";
        const auto answer = service->answer_peer(hq(action.empty() ? route.action : action), request);
        last = *answer;
        const auto told = json::try_parse(answer->body);
        std::string text = std::to_string(answer->status);
        if (told && told->contains("error")) return text + " " + (*told)["error"].get<std::string>();
        if (told && told->contains("phase")) return text + " " + (*told)["phase"].get<std::string>();
        return text;
    }
    /** Once the job is over: "<phase> <outcome>". */
    std::string ended() {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        for (;;) {
            const auto job = service->runner().get("11111111-2222-4333-8444-555555555555");
            if (job && (job->phase() == "released" || job->phase() == "release_unknown")) return job->phase() + " " + job->outcome();
            if (std::chrono::steady_clock::now() > until) return "still " + (job ? job->phase() : "none");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    void wait_for(const std::string& phase) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < until) {
            if (const auto job = service->runner().active(); job && job->phase() == phase) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    backend::LocalResponse last;
};

const std::string kJob = "/11111111-2222-4333-8444-555555555555";

} // namespace

LAPILLI_TEST("a job runs once, its files are checked, and its runtime is given back") {
    Site site;
    const Json request = Site::request();
    LAPILLI_CHECK_EQ(site.ask("POST", "", request), std::string("202 accepted"));
    LAPILLI_CHECK(site.ask("POST", "", request).starts_with("200 "));
    Json later = request;
    later["deadlineAt"] = request["deadlineAt"].get<long long>() + 1;
    LAPILLI_CHECK_EQ(site.ask("POST", "", later), std::string("409 colab_idempotency_conflict"));
    LAPILLI_CHECK_EQ(site.ended(), std::string("released completed"));
    LAPILLI_CHECK_EQ(site.colab.count("new"), 1LL);
    LAPILLI_CHECK_EQ(json::stringify(Json(site.colab.seen())),
                     std::string(R"(["usage","new","usage","sessions","exec","download","download","stop","usage","sessions"])"));
    LAPILLI_CHECK_EQ(site.colab.exec_env, "CC_CLOUD_INPUT={\"attemptId\":\"attempt-1\",\"sourceRevision\":\"" + kRevision + "\",\"uploads\":{}}");

    LAPILLI_CHECK_EQ(site.ask("GET", kJob), std::string("200 released"));
    // What a head office checks a receipt with.
    const auto receipt = parse_receipt(json::parse(site.last.body));
    LAPILLI_CHECK(receipt.has_value());
    LAPILLI_CHECK_EQ(json::stringify(*receipt), site.last.body);
    std::string phases;
    for (const Json& event : (*receipt)["events"]) phases += event["phase"].get<std::string>() + " ";
    LAPILLI_CHECK_EQ(phases, std::string("accepted allocating executing collecting releasing released "));
    LAPILLI_CHECK(site.last.body.find(site.root) == std::string::npos);
    LAPILLI_CHECK(site.last.body.find("endpoint-1") == std::string::npos);

    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json::object()), std::string("200"));
    LAPILLI_CHECK(parse_manifest(json::parse(site.last.body)).has_value());
    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json{{"name", "model.bin"}}), std::string("200"));
    LAPILLI_CHECK_EQ(site.last.body, kOutput);
    LAPILLI_CHECK_EQ(site.last.content_type, std::string("application/octet-stream"));
    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json{{"name", "other.bin"}}), std::string("404 colab_artifact_missing"));
    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json{{"name", "../model.bin"}}), std::string("400 colab_invalid_collect"));
    lapilli::fs::write_file(lapilli::fs::from_utf8(site.root + kJob + "/files/model.bin"), "mode1");
    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json{{"name", "model.bin"}}), std::string("503 colab_artifact_unavailable"));
}

LAPILLI_TEST("nothing is asked of Google without the owner, a sign-in and the registered program") {
    Site site;
    Json other = Site::request();
    other["ownerId"] = "someone";
    LAPILLI_CHECK_EQ(site.ask("POST", "", other), std::string("403 colab_start_not_allowed"));
    Json unasked = Site::request();
    unasked["ownerStart"] = false;
    LAPILLI_CHECK_EQ(site.ask("POST", "", unasked), std::string("400 colab_invalid_submit"));
    Json card = Site::request();
    card["gpu"] = "A100";
    LAPILLI_CHECK_EQ(site.ask("POST", "", card), std::string("400 colab_program_mismatch"));
    Json past = Site::request();
    past["deadlineAt"] = 1;
    LAPILLI_CHECK_EQ(site.ask("POST", "", past), std::string("400 colab_deadline_elapsed"));
    LAPILLI_CHECK(site.colab.seen().empty());
    site.allow_launch = false;
    LAPILLI_CHECK_EQ(site.ask("POST", "", Site::request()), std::string("503 colab_not_ready"));
    LAPILLI_CHECK(site.colab.seen().empty());
    site.allow_launch = true;
    site.colab.signed_in = false;
    LAPILLI_CHECK_EQ(site.ask("POST", "", Site::request()), std::string("503 colab_not_ready"));
    site.colab.signed_in = true;
    lapilli::fs::write_file(lapilli::fs::from_utf8(site.dir.file("registered.py")), "changed");
    LAPILLI_CHECK_EQ(site.ask("POST", "", Site::request()), std::string("202 accepted"));
    LAPILLI_CHECK_EQ(site.ended(), std::string("released failed"));
    LAPILLI_CHECK_EQ(site.colab.count("usage"), static_cast<long long>(site.colab.seen().size()));
}

LAPILLI_TEST("only the head office, and only for what it was granted") {
    Site site;
    LAPILLI_CHECK_EQ(site.ask("GET", kJob, Json(), kSubmit), std::string("403 colab_peer_forbidden"));
    LAPILLI_CHECK_EQ(site.ask("GET", kJob), std::string("404 colab_job_missing"));
    LAPILLI_CHECK_EQ(site.ask("GET", "/nope"), std::string("404 colab_job_missing"));
    LAPILLI_CHECK_EQ(site.ask("GET", ""), std::string("none"));
    LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/other"), std::string("none"));
    backend::LocalRequest request;
    request.method = "GET";
    request.path = kMeshJobs + kJob;
    const auto status_of = [&](const federation::Caller& caller) { return site.service->answer_peer(caller, request)->status; };
    auto caller = Site::hq(kStatus);
    caller.peer_id = "p2";
    LAPILLI_CHECK_EQ(status_of(caller), 403);
    caller = Site::hq(kStatus);
    caller.auth_mode = "legacy-monitor";
    LAPILLI_CHECK_EQ(status_of(caller), 403);
    caller = Site::hq(kStatus);
    caller.expires_at = 1;
    LAPILLI_CHECK_EQ(status_of(caller), 403);
    caller = Site::hq(kStatus);
    caller.grants[0].resource = "service:other";
    LAPILLI_CHECK_EQ(status_of(caller), 403);
}

LAPILLI_TEST("a job ends at the site's own limit, when it is cancelled, and when what it made is not what it said") {
    {
        Site site;
        site.settings["colab"]["maxRuntimeSeconds"] = 1;
        site.open();
        site.colab.endless = true;
        (void)site.ask("POST", "", Site::request());
        LAPILLI_CHECK_EQ(site.ended(), std::string("released deadline"));
        LAPILLI_CHECK_EQ(site.colab.count("stop"), 1LL);
    }
    {
        Site site;
        site.colab.endless = true;
        (void)site.ask("POST", "", Site::request());
        LAPILLI_CHECK_EQ(site.ask("POST", "", Site::request("another")), std::string("409 colab_site_busy"));
        site.wait_for("executing");
        LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/cancel", Json::object()), std::string("200 executing"));
        LAPILLI_CHECK_EQ(json::parse(site.last.body)["stopReason"].get<std::string>(), std::string("cancelled"));
        LAPILLI_CHECK_EQ(site.ended(), std::string("released cancelled"));
        LAPILLI_CHECK_EQ(site.ask("POST", kJob + "/collect", Json::object()), std::string("409 colab_artifacts_unavailable"));
    }
    {
        Site site;
        site.colab.made = "mode1";
        (void)site.ask("POST", "", Site::request());
        LAPILLI_CHECK_EQ(site.ended(), std::string("released failed"));
        LAPILLI_CHECK(site.service->runner().get(kJob.substr(1))->state["files"].empty());
    }
}

LAPILLI_TEST("a runtime that cannot be named keeps its place, also after a restart") {
    Site site;
    site.colab.allocates = false;
    const Json request = Site::request();
    (void)site.ask("POST", "", request);
    LAPILLI_CHECK_EQ(site.ended(), std::string("release_unknown unknown"));
    site.close();
    site.open();
    site.service->start();
    LAPILLI_CHECK_EQ(site.ask("POST", "", Site::request("another")), std::string("409 colab_site_busy"));
    LAPILLI_CHECK_EQ(site.ask("POST", "", request), std::string("200 release_unknown"));
    LAPILLI_CHECK_EQ(site.colab.count("new"), 1LL);
    LAPILLI_CHECK_EQ(site.colab.count("exec"), 0LL);
}

LAPILLI_TEST("a job left by a process that ended is given back by the next one") {
    Site site;
    site.colab.endless = true;
    (void)site.ask("POST", "", Site::request());
    site.wait_for("executing");
    site.close();
    LAPILLI_CHECK_EQ(site.colab.count("stop"), 1LL);
    site.open();
    LAPILLI_CHECK_EQ(site.ended(), std::string("released interrupted"));
}

LAPILLI_TEST("the output of `colab sessions` is taken only when it is clear") {
    const std::string one = "[ex-1] e-1 | Hardware: T4 | Shape: Standard | Variant: GPU";
    LAPILLI_CHECK_EQ(parse_sessions("hello\n  " + one + "\r\n")->size(), std::size_t{1});
    LAPILLI_CHECK_EQ(parse_sessions(one)->front().endpoint, std::string("e-1"));
    LAPILLI_CHECK(parse_sessions("[colab] No active sessions found on server.\n")->empty());
    LAPILLI_CHECK(!parse_sessions(""));
    LAPILLI_CHECK(!parse_sessions("[ex 1] e-1 | Hardware: T4 | Shape: Standard | Variant: GPU"));
    LAPILLI_CHECK(!parse_sessions(one + "\n[colab] No active sessions found on server."));
}

LAPILLI_TEST("the command is never started for somebody else") {
    Command command;
    command.cli = Json{{"cliPath", "/bin/true"}, {"osUser", "nobody-of-that-name"}};
    LAPILLI_CHECK(!run_colab(command, 0).ok);
}

LAPILLI_TEST("a settings file with anything more is refused") {
    Site site;
    LAPILLI_CHECK(parse_settings(site.settings).has_value());
    Json more = site.settings;
    more["colab"]["token"] = "x";
    LAPILLI_CHECK(!parse_settings(more));
    more = site.settings;
    more["colab"]["programs"]["train"]["outputs"] = Json::array({"a.bin", "A.BIN"});
    LAPILLI_CHECK(!parse_settings(more));
    more["colab"]["programs"]["train"]["outputs"] = Json::array({"CC-result.json"});
    LAPILLI_CHECK(!parse_settings(more));
    more["colab"]["programs"]["train"]["outputs"] = Json::array({"nul.txt"});
    LAPILLI_CHECK(!parse_settings(more));
    LAPILLI_CHECK_EQ(json::stringify(load_settings(std::nullopt)), std::string("{}"));
}


LAPILLI_TEST("the site this one leads is asked over the mesh, and what it says is checked") {
    test::MeshFixture mesh;
    mesh.write_policy(R"({"site-1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"}})");
    (void)mesh.add_peer("site-1");
    const auto client = mesh.client();
    std::vector<std::string> asked;
    int status = 200;
    std::string file = "model";
    backend::ColabOptions options;
    options.database = mesh.database.get();
    options.settings = Json{{"hq", {{"sitePeerId", "site-1"}}}};
    options.peers = mesh.peers.get();
    options.client = &client;
    options.fetch = [&](const lapilli::http::ClientRequest& request) {
        asked.push_back(request.method + " " + request.url);
        if (request.url.ends_with("/collect")) {
            auto answer = test::MeshFixture::answer(200, file);
            answer.headers = {{"content-type", "application/octet-stream"}, {"content-length", "5"}, {"x-artifact-sha256", lapilli::crypto::sha256_hex("model")}};
            return answer;
        }
        return test::MeshFixture::answer(status, status == 200 ? "{}" : R"({"error":"colab_job_missing"})");
    };
    options.allow_launch = [] { return true; };
    options.now_ms = [&mesh] { return mesh.now; };
    options.new_id = [] { return std::string("id"); };
    options.log = [](int, const std::string&, const Json&) {};
    const backend::Colab service(std::move(options));
    const std::string id = "11111111-2222-4333-8444-555555555555";
    const auto collected = service.ask("site-1", kCollect, id, Json{{"name", "model.bin"}});
    LAPILLI_CHECK_EQ(collected.status, 200);
    LAPILLI_CHECK_EQ(collected.bytes, std::string("model"));
    LAPILLI_CHECK_EQ(collected.value["sha256"], Json(lapilli::crypto::sha256_hex("model")));
    file = "other";
    LAPILLI_CHECK_EQ(service.ask("site-1", kCollect, id, Json{{"name", "model.bin"}}).status, 502);
    // No receipt.
    LAPILLI_CHECK_EQ(service.ask("site-1", kStatus, id, nullptr).status, 502);
    status = 404;
    LAPILLI_CHECK_EQ(service.ask("site-1", kCancel, id, Json::object()).value["error"], Json("colab_job_missing"));
    LAPILLI_CHECK_EQ(asked.back(), "POST https://b.test/api/v1/federation/colab/jobs/" + id + "/cancel");
    LAPILLI_CHECK_EQ(service.ask("site-2", kStatus, id, nullptr).value["error"], Json("colab_site_not_registered"));
}
