// Domain: compute
// What Concordia asks over the connection between services beside the services themselves: an AWS job (spec/interface/
// aws-compute.md), a Colab job at the site this one leads (colab.md), and a build Revisor wants done elsewhere (operations.md).
#include "aws_compute/job_chains.hpp"
#include "chain/service_node.hpp"
#include "colab/peer_chains.hpp"
#include "db/excubitor_schema.hpp"
#include "operations/site_sources.hpp"
#include "revisor_build/dispatch_chains.hpp"
#include "support/fake_authority.hpp"
#include "support/mesh_fixture.hpp"
#include "support/test_support.hpp"
#include "support/throwaway_identity.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace aws = excubitor::aws_compute;
namespace rb = excubitor::revisor_build;

namespace {

/** Long enough for any machine: a test never waits for this to pass. */
constexpr std::chrono::seconds kLong{60};
constexpr std::chrono::milliseconds kSoon{5};
const std::string kJob = "11111111-2222-4333-8444-555555555555";

Json lapilli_of(const portus::Json& value) { return lapilli::json::parse(value.dump()); }
std::string key_of(const celeritas::Identity& identity) { return celeritas::public_key_sha256(identity.certificate_pem).value(); }

/** The part of the backend that is asked, and Concordia and another service that ask. */
struct Entrance {
    test::TempDir dir;
    std::unique_ptr<db::SharedDatabase> database;
    std::unique_ptr<chain::ChainLedger> ledger;
    chain::LedgerLock lock{":memory:"};
    chain::NodeChains carriage{[](const portus::ChainKey&, portus::ChainEnvelope&, const portus::ChainUnit*) {}, [](int, const std::string&, const Json&) {}};
    std::function<void(const portus::ChainKey&)> stop_units = [](const portus::ChainKey&) {};
    std::unique_ptr<chain::ServiceChains> chains;
    chain::HeldFiles files{portus::now_ms};
    const std::string suffix = "-" + lapilli::crypto::random_hex(4);
    const celeritas::Identity cernere = test::throwaway_identity(), own = test::throwaway_identity(), concordia = test::throwaway_identity(), other = test::throwaway_identity();
    test::FakeAuthority authority{cernere, "cernere" + suffix, {{"excubitor", {.key = key_of(own), .may_call = {}, .scopes = {}}},
                                                               {"concordia", {.key = key_of(concordia), .may_call = {"excubitor"}, .scopes = {"compute:control"}}},
                                                               {"actio", {.key = key_of(other), .may_call = {"excubitor"}, .scopes = {"compute:control"}}}}};
    std::unique_ptr<chain::ServiceNode> node;
    std::map<std::string, std::unique_ptr<celeritas::Node>> askers;

    explicit Entrance(std::vector<portus::ChainOperation> declared) {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database created(path, true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(path);
        ledger = std::make_unique<chain::ChainLedger>(*database);
        chain::ServiceChainsDeps deps;
        deps.ledger = ledger.get();
        deps.lock = &lock;
        deps.send = [this](const portus::ChainOutgoing& frame) { (void)carriage.send(frame); };
        deps.release = [this](const portus::ChainDestination& to) { carriage.release(to); };
        deps.stop_units = [this](const portus::ChainKey& key, const std::vector<std::string>&) { stop_units(key); };
        deps.now_ms = portus::now_ms;
        deps.log = [](int, const std::string&, const Json&) {};
        chains = std::make_unique<chain::ServiceChains>(std::move(deps), std::move(declared));
        chains->start();
        carriage.use(*chains);
        chain::ServiceLink link;
        link.private_key = own.private_key_pem;
        link.authority_keys = {authority.key()};
        link.client_id = authority.client_id("excubitor");
        link.client_secret = authority.client_secret("excubitor");
        node = std::make_unique<chain::ServiceNode>(link, chain::ServiceNodeNames{"excubitor" + suffix, "cernere" + suffix}, [](const std::string&) {});
    }
    void open(std::vector<celeritas::Operation> operations) {
        node->open(std::move(operations));
        for (int i = 0; i < 6000 && node->revision() != authority.revision(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        LAPILLI_CHECK_EQ(node->revision(), authority.revision());
        for (const auto& [name, identity] : {std::pair("concordia", &concordia), std::pair("actio", &other)}) {
            celeritas::NodeOptions options;
            options.service = name;
            options.local = false;
            options.identity = *identity;
            options.peer_check = [wanted = key_of(own)](const celeritas::PeerKey& key) { return key.sha256 == wanted ? std::optional<std::string>("excubitor") : std::nullopt; };
            auto started = celeritas::Node::start(std::move(options));
            LAPILLI_CHECK(started.node != nullptr);
            askers[name] = std::move(started.node);
        }
    }
    /** Before the work of the test's own objects ends. */
    void shut() {
        for (auto& [name, asker] : askers) asker->stop();
        node->stop();
    }
    void close() {
        chains->stop();
        carriage.shut();
    }

    [[nodiscard]] std::function<bool(const std::string&)> permitted() {
        return [this](const std::string& service) { return service == "concordia" && node->has_scope(service, "compute:control"); };
    }
    celeritas::Answer ask(std::uint16_t operation, const Json& params, const std::string& who = "concordia") {
        celeritas::Outgoing request;
        request.operation = operation;
        request.contract_version = chain::kOwnContractVersion;
        request.service_auth = authority.credential(who, "excubitor");
        request.params = portus::cbor_encode(portus::Json::parse(lapilli::json::stringify(params))).bytes.value();
        return askers.at(who)->peer({.service = "excubitor", .local_name = "excubitor" + suffix}).call(std::move(request), kLong);
    }
    static Json with_ctx(const std::string& chain, Json params) {
        params["ctx"] = Json{{"chain", chain}, {"call", "1"}, {"unitLimit", 16}, {"waitMs", 20}};
        return params;
    }
    /** The same request until `until` is there: only the first one begins anything. */
    Json seen(std::uint16_t operation, const std::string& chain, const Json& params, const std::string& until);
    Json ended(std::uint16_t operation, const std::string& chain, const Json& params) { return seen(operation, chain, params, ""); }
};

/** "refused REASON" or the units in order: "name", "name:status" or "name:failed(kind)". */
std::string shown(const Json& envelope) {
    std::vector<Json> rows(envelope["trace"].begin(), envelope["trace"].end());
    std::ranges::sort(rows, {}, [](const Json& row) { return row["unit"].get<std::string>(); });
    std::string out;
    for (const Json& row : rows) {
        const std::string status = row["status"];
        out += (out.empty() ? "" : " ") + row["name"].get<std::string>();
        if (row.contains("error")) out += "(" + row["error"]["kind"].get<std::string>() + ")";
        else if (status != "succeeded") out += ":" + status;
    }
    return out;
}

std::string refusal(const celeritas::Answer& answer) {
    if (!answer.refused) return "taken";
    const std::string reason = chain::reason_of(*answer.refused);
    return chain::to_string(static_cast<chain::OwnError>(answer.refused->code)) + (reason.empty() ? "" : " " + reason);
}

Json Entrance::seen(std::uint16_t operation, const std::string& chain, const Json& params, const std::string& until) {
    Json last;
    for (int i = 0; i < 3000; ++i) {
        const auto answer = ask(operation, with_ctx(chain, params));
        if (!answer.body) throw std::runtime_error("no answer: " + refusal(answer) + " " + answer.reason);
        last = lapilli_of(*answer.body);
        if (until.empty() ? last["chainState"] != "pending" : shown(last) == until) return last;
        std::this_thread::sleep_for(kSoon);
    }
    throw std::runtime_error("still " + shown(last));
}

Json result_of(const Json& envelope, const std::string& name) {
    for (const Json& row : envelope["trace"]) {
        if (row["name"] == name) return row.value("result", Json(nullptr));
    }
    return nullptr;
}
std::string effect_of(const Json& envelope, const std::string& name) {
    for (const Json& row : envelope["trace"]) {
        if (row["name"] == name) return row.value("effect", "");
    }
    return "";
}

// ----- AWS -----

struct AwsSite {
    Entrance entrance{{aws::job_chain_declaration()}};
    int ids = 0;
    std::mutex mutex;
    const std::function<std::string()> new_id = [this] {
        std::lock_guard guard(mutex);
        return "00000000-0000-4000-8000-00000000000" + std::to_string(++ids);
    };
    aws::ComputeRegistry registry{*entrance.database, new_id};
    aws::JobJournal journal{*entrance.database, new_id};
    std::atomic<bool> configured = true;
    std::atomic<bool> allow_launch = true;
    aws::JobChains jobs{{entrance.chains.get(), &entrance.carriage, &registry, &journal, [this] { return configured.load(); }, [this] { return allow_launch.load(); }, entrance.permitted(),
                         portus::now_ms, [](int, const std::string&, const Json&) {}, kSoon}};

    AwsSite() {
        for (const char* id : {"trainer", "spare"}) {
            const Json target{{"id", id}, {"name", "T"}, {"kind", "fargate"}, {"region", "ap-northeast-1"}, {"maxRuntimeSeconds", 600},
                              {"cluster", "arn:aws:ecs:ap-northeast-1:000000000000:cluster/work"}, {"taskDefinition", "arn:aws:ecs:ap-northeast-1:000000000000:task-definition/work:1"},
                              {"subnets", Json::array({"subnet-0123456789abcdef0"})}, {"securityGroups", Json::array({"sg-0123456789abcdef0"})}, {"assignPublicIp", false},
                              {"runners", Json::array({Json{{"id", "train"}, {"inputKeys", Json::array({"MODE"})}, {"container", "main"}}})}};
            const auto parsed = aws::parse_target(target);
            LAPILLI_CHECK(parsed.has_value());
            LAPILLI_CHECK_EQ(registry.put(*parsed), std::string("saved"));
        }
        entrance.open(jobs.operations());
    }
    ~AwsSite() {
        entrance.shut();
        jobs.stop();
        entrance.close();
    }
    static Json job(const std::string& name, const std::string& target = "trainer") {
        return Json{{"job", {{"target_id", target}, {"job_id", name}, {"runner", "train"}, {"inputs", {{"MODE", "any text: 日本語"}}}, {"deadline", "2099-01-01T00:00:00.000Z"}}}};
    }
    /** What the loop does with a job that is due, as far as AWS plays no part. */
    std::string claimed(const std::string& name) {
        const auto job = journal.named(name);
        LAPILLI_CHECK(job && journal.claim_launch(job->id, portus::now_ms()));
        return job->id;
    }
};

// ----- Colab -----

/** The site this one leads: what it says of its job is set by the test. Thread-safety: thread-safe. */
struct ColabSite {
    Entrance entrance{colab::peer_chain_declarations()};
    std::mutex mutex;
    Json receipt = Json{{"id", kJob}, {"programId", "train"}, {"sourceRevision", std::string(40, 'a')}, {"gpu", "T4"}, {"phase", "accepted"}, {"outcome", nullptr}, {"stopReason", nullptr},
                        {"createdAt", 1000}, {"deadlineAt", 2000}, {"files", Json::array()}, {"events", Json::array({Json{{"at", 1000}, {"phase", "accepted"}}})}};
    /** Instead of the receipt; status 0: none. */
    colab::PeerAnswer instead;
    std::vector<std::string> asked;
    colab::PeerChains jobs{{entrance.chains.get(), &entrance.carriage, &entrance.files, [](const std::string& site) { return site == "site-1"; },
                            [this](const std::string&, const char* action, const std::string& id, const Json& payload) { return answer(action, id, payload); }, entrance.permitted(), portus::now_ms, kSoon,
                            std::chrono::milliseconds(20)}};

    ColabSite() {
        entrance.stop_units = [this](const portus::ChainKey& key) { jobs.stop_units(key); };
        chain::OwnWork& work = own_work;
        auto operations = jobs.operations();
        // What a file is fetched with; the rest of it is not asked here.
        operations.push_back(work.operation(chain::kSiteFileRead, [this](const celeritas::Request& request, const celeritas::Reply& reply) {
            const auto piece = entrance.files.read(request.caller.service, chain::text_in(request.params, "ref"), 0, "");
            chain::finish(reply, portus::Json::object({{"data", piece.bytes}, {"refusal", piece.refusal.value_or("")}}));
        }));
        entrance.open(std::move(operations));
    }
    ~ColabSite() {
        entrance.shut();
        own_work.stop();
        jobs.stop();
        entrance.close();
    }
    chain::OwnWork own_work;

    colab::PeerAnswer answer(const std::string& action, const std::string& id, const Json& payload) {
        std::lock_guard guard(mutex);
        asked.push_back(action + " " + id + (action == colab::kSubmit ? payload.value("idempotencyKey", "") : ""));
        if (instead.status != 0) return instead;
        if (action == colab::kCollect && payload.contains("name")) return {200, Json{{"name", payload["name"]}, {"bytes", 5}, {"sha256", lapilli::crypto::sha256_hex("model")}}, "model"};
        if (action == colab::kCollect) return {200, Json{{"files", receipt["files"]}}};
        if (action == colab::kCancel && receipt["outcome"].is_null()) receipt["stopReason"] = "cancelled";
        return {action == colab::kSubmit ? 202 : 200, receipt};
    }
    void now(const std::string& phase, const Json& more = Json::object()) {
        std::lock_guard guard(mutex);
        receipt["phase"] = phase;
        receipt["events"].push_back(Json{{"at", 1000}, {"phase", phase}});
        for (const auto& [name, value] : more.items()) receipt[name] = value;
    }
    void say(colab::PeerAnswer answer) {
        std::lock_guard guard(mutex);
        instead = std::move(answer);
    }
    int count(const std::string& action) {
        std::lock_guard guard(mutex);
        return static_cast<int>(std::ranges::count_if(asked, [&](const std::string& each) { return each.starts_with(action); }));
    }
    static Json job(const std::string& name = "attempt-1") {
        return Json{{"site", "site-1"},
                    {"job", {{"idempotencyKey", name}, {"ownerId", "owner"}, {"ownerStart", true}, {"programId", "train"}, {"sourceRevision", std::string(40, 'a')}, {"programSha256", std::string(64, 'b')},
                             {"gpu", "T4"}, {"deadlineAt", 4102444800000}, {"code", "public"}, {"data", "non_confidential"}}}};
    }
};

const Json kFiles = Json::array({Json{{"name", "cc-result.json"}, {"bytes", 2}, {"sha256", std::string(64, 'c')}}});

} // namespace

LAPILLI_TEST("an AWS job: the chain ends once it runs, and the same job again is not started twice") {
    AwsSite site;
    const Json job = AwsSite::job("job:1");
    LAPILLI_CHECK_EQ(shown(site.entrance.seen(chain::kAwsJobSubmit, "c-1", job, "aws-job-submit:running reserve launch:running")), std::string("aws-job-submit:running reserve launch:running"));
    const std::string id = site.claimed("job:1");
    site.journal.launched(id, "arn:task", portus::now_ms());
    const Json done = site.entrance.ended(chain::kAwsJobSubmit, "c-1", job);
    LAPILLI_CHECK_EQ(shown(done), std::string("aws-job-submit reserve launch"));
    LAPILLI_CHECK_EQ(result_of(done, "reserve")["operationId"], Json(id));
    LAPILLI_CHECK_EQ(result_of(done, "launch"), (Json{{"kind", "fargate"}, {"resourceId", "arn:task"}}));
    LAPILLI_CHECK_EQ(done["data"]["submission"], Json("accepted"));
    LAPILLI_CHECK_EQ(result_of(site.entrance.ended(chain::kAwsJobSubmit, "c-2", job), "reserve")["operationId"], Json(id));
    LAPILLI_CHECK_EQ(site.journal.list(false, 10, 0).size(), std::size_t{1});
    // What was given to the job is in its own row, not in the chain's.
    const auto kept = site.entrance.database->with([](db::Database& db) { return db::as_text(db.all("SELECT group_concat(record) FROM process_chains")[0][0]).value_or(""); });
    LAPILLI_CHECK(kept.find("any text") == std::string::npos && kept.find("reserve") != std::string::npos);

    LAPILLI_CHECK_EQ(shown(site.entrance.ended(chain::kAwsJobSubmit, "c-3", AwsSite::job("job:2"))), std::string("aws-job-submit(child-failed) reserve(target-busy) launch:skipped"));
    (void)site.entrance.seen(chain::kAwsJobSubmit, "c-4", AwsSite::job("job:3", "spare"), "aws-job-submit:running reserve launch:running");
    site.journal.finish_without_resource(site.claimed("job:3"), "rejected", "launch_rejected", portus::now_ms());
    const Json rejected = site.entrance.ended(chain::kAwsJobSubmit, "c-4", AwsSite::job("job:3", "spare"));
    LAPILLI_CHECK_EQ(shown(rejected), std::string("aws-job-submit(child-failed) reserve launch(launch-rejected)"));
    LAPILLI_CHECK_EQ(effect_of(rejected, "launch"), std::string("none"));

    const auto read = site.entrance.ask(chain::kAwsJobRead, Json{{"jobId", "job:1"}});
    LAPILLI_CHECK(read.body && lapilli_of(*read.body)["job"]["operation_id"] == id);
    LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kAwsJobRead, Json{{"operationId", "none"}})), std::string("EXCUBITOR_REJECTED job_not_found"));
    LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kAwsJobRead, Json{{"operationId", id}, {"jobId", "job:1"}})), std::string("EXCUBITOR_INVALID_ARGUMENT"));
    const auto stopped = site.entrance.ask(chain::kAwsJobCancel, Json{{"operationId", id}});
    LAPILLI_CHECK(stopped.body && lapilli_of(*stopped.body)["job"]["release"] == "requested");
    const auto targets = site.entrance.ask(chain::kAwsTargetList, Json::object());
    LAPILLI_CHECK(targets.body && lapilli_of(*targets.body)["targets"].size() == 2 && lapilli_of(*targets.body)["credentials"]["configured"] == true);
}

LAPILLI_TEST("an AWS job that cannot be: who asks, what is asked, and what is missing here") {
    AwsSite site;
    const auto ask = [&](const char* chain, Json params, const char* who = "concordia") { return refusal(site.entrance.ask(chain::kAwsJobSubmit, Entrance::with_ctx(chain, std::move(params)), who)); };
    LAPILLI_CHECK_EQ(ask("c-1", AwsSite::job("job:1"), "actio"), std::string("EXCUBITOR_FORBIDDEN"));
    LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kAwsTargetList, Json::object(), "actio")), std::string("EXCUBITOR_FORBIDDEN"));
    Json more = AwsSite::job("job:1");
    more["force"] = true;
    LAPILLI_CHECK_EQ(ask("c-1", more), std::string("EXCUBITOR_INVALID_ARGUMENT"));
    Json bad = AwsSite::job("job:1");
    bad["job"]["deadline"] = "tomorrow";
    LAPILLI_CHECK_EQ(ask("c-1", bad), std::string("EXCUBITOR_INVALID_ARGUMENT"));
    site.allow_launch = false;
    LAPILLI_CHECK_EQ(ask("c-1", AwsSite::job("job:1")), std::string("EXCUBITOR_REJECTED launch_disabled"));
    site.allow_launch = true;
    site.configured = false;
    LAPILLI_CHECK_EQ(shown(site.entrance.ended(chain::kAwsJobSubmit, "c-1", AwsSite::job("job:1"))), std::string("aws-job-submit(child-failed) reserve(credentials-unavailable) launch:skipped"));
    LAPILLI_CHECK_EQ(site.journal.list(false, 10, 0).size(), std::size_t{0});
}

LAPILLI_TEST("a Colab job is followed until its runtime is given back") {
    ColabSite site;
    const Json job = ColabSite::job();
    const auto until = [&](const std::string& units) { LAPILLI_CHECK_EQ(shown(site.entrance.seen(chain::kColabJobSubmit, "c-1", job, units)), units); };
    const std::string open = "colab-peer-job:running peer-check site-job:running accept session:running ";
    until(open + "allocate:running execute:accepted collect:accepted");
    site.now("allocating");
    site.now("executing");
    until(open + "allocate execute:running collect:accepted");
    // It does not matter that the site is away for a while.
    site.say({502, Json{{"error", "colab_site_response_unverified"}}});
    std::this_thread::sleep_for(kSoon * 4);
    site.say({});
    site.now("collecting");
    until(open + "allocate execute collect:running");
    site.now("releasing", Json{{"outcome", "failed"}, {"files", kFiles}});
    until(open + "allocate execute collect");
    site.now("released");
    const Json done = site.entrance.ended(chain::kColabJobSubmit, "c-1", job);
    LAPILLI_CHECK_EQ(shown(done), std::string("colab-peer-job peer-check site-job accept session allocate execute collect"));
    LAPILLI_CHECK_EQ(result_of(done, "accept"), (Json{{"id", kJob}, {"deadlineAt", 2000}}));
    LAPILLI_CHECK_EQ(result_of(done, "session"), (Json{{"outcome", "failed"}, {"released", true}}));
    LAPILLI_CHECK_EQ(result_of(done, "collect")["files"], kFiles);
    LAPILLI_CHECK_EQ(done["data"]["phase"], Json("released"));
    LAPILLI_CHECK_EQ(site.count(colab::kSubmit), 1);
}

LAPILLI_TEST("a Colab job that does not go well says where") {
    {
        ColabSite site;
        site.say({409, Json{{"error", "colab_site_busy"}}});
        const Json busy = site.entrance.ended(chain::kColabJobSubmit, "c-1", ColabSite::job());
        LAPILLI_CHECK_EQ(shown(busy), std::string("colab-peer-job(child-failed) peer-check site-job(child-failed) accept(site-busy)"));
        LAPILLI_CHECK_EQ(effect_of(busy, "accept"), std::string("none"));
        site.say({502, Json{{"error", "colab_site_response_unverified"}}});
        const Json lost = site.entrance.ended(chain::kColabJobSubmit, "c-2", ColabSite::job());
        LAPILLI_CHECK_EQ(shown(lost), std::string("colab-peer-job(child-failed) peer-check site-job(child-failed) accept(site-unverified)"));
        LAPILLI_CHECK_EQ(effect_of(lost, "accept"), std::string("unknown"));
        // Another request with the same key finds the job there; what it did meanwhile is caught up with.
        site.say({});
        site.now("allocating");
        site.now("releasing", Json{{"outcome", "unknown"}});
        site.now("released");
        const Json failed = site.entrance.ended(chain::kColabJobSubmit, "c-3", ColabSite::job());
        LAPILLI_CHECK_EQ(shown(failed), std::string("colab-peer-job(child-failed) peer-check site-job(child-failed) accept session(child-failed) allocate(allocation-failed) execute:skipped collect:skipped"));
    }
    ColabSite site;
    site.now("allocating");
    site.now("executing");
    site.now("releasing", Json{{"outcome", "deadline"}, {"stopReason", "deadline"}});
    site.now("release_unknown");
    const Json unsure = site.entrance.ended(chain::kColabJobSubmit, "c-1", ColabSite::job());
    LAPILLI_CHECK(shown(unsure).ends_with("execute(deadline-elapsed) collect:skipped"));
    LAPILLI_CHECK_EQ(effect_of(unsure, "session"), std::string("unknown"));
}

LAPILLI_TEST("a cancelled chain stops the Colab job, and ends when the site has given the runtime back") {
    ColabSite site;
    site.now("allocating");
    site.now("executing");
    const Json job = ColabSite::job();
    const std::string open = "colab-peer-job:running peer-check site-job:running accept session:running ";
    const Json running = site.entrance.seen(chain::kColabJobSubmit, "c-1", job, open + "allocate execute:running collect:accepted");
    portus::CancelChainRequest cancel;
    cancel.chain = "c-1";
    cancel.call = "1";
    LAPILLI_CHECK(!site.entrance.chains->cancel({"concordia", ""}, cancel, [](const portus::CancelChainReply&) {}));
    for (int i = 0; i < 3000 && site.count(colab::kCancel) == 0; ++i) std::this_thread::sleep_for(kSoon);
    LAPILLI_CHECK_EQ(site.count(colab::kCancel), 1);
    site.now("releasing", Json{{"outcome", "cancelled"}});
    site.now("released");
    const Json done = site.entrance.ended(chain::kColabJobSubmit, "c-1", job);
    LAPILLI_CHECK_EQ(done["chainState"], Json("cancelled"));
    LAPILLI_CHECK_EQ(shown(done), std::string("colab-peer-job:cancelled peer-check site-job:cancelled accept session:cancelled allocate execute:cancelled collect:skipped"));
    LAPILLI_CHECK_EQ(effect_of(done, "session"), std::string("committed"));
}

LAPILLI_TEST("what is asked of the Colab site once: a receipt, a stop, a list, and a file that is fetched by its name") {
    ColabSite site;
    const Json one{{"site", "site-1"}, {"id", kJob}};
    const Json read = site.entrance.ended(chain::kColabJobRead, "c-1", one);
    LAPILLI_CHECK_EQ(shown(read), std::string("colab-peer-read peer-check site-call"));
    LAPILLI_CHECK_EQ(read["data"]["id"], Json(kJob));
    LAPILLI_CHECK_EQ(site.entrance.ended(chain::kColabJobCancel, "c-2", one)["data"]["stopReason"], Json("cancelled"));
    Json file = one;
    file["name"] = "model.bin";
    const Json given = site.entrance.ended(chain::kColabJobCollect, "c-3", file)["data"];
    LAPILLI_CHECK_EQ(given["bytes"], Json(5));
    const auto fetched = site.entrance.ask(chain::kSiteFileRead, Json{{"ref", given["ref"]}});
    LAPILLI_CHECK(fetched.body && lapilli_of(*fetched.body)["data"] == "model");
    LAPILLI_CHECK(lapilli_of(*site.entrance.ask(chain::kSiteFileRead, Json{{"ref", given["ref"]}}, "actio").body)["refusal"] == "file_not_held");

    site.say({404, Json{{"error", "colab_job_missing"}}});
    LAPILLI_CHECK_EQ(shown(site.entrance.ended(chain::kColabJobRead, "c-4", one)), std::string("colab-peer-read(child-failed) peer-check site-call(job-missing)"));
    const auto ask = [&](Json params, const char* who = "concordia") { return refusal(site.entrance.ask(chain::kColabJobRead, Entrance::with_ctx("c-5", std::move(params)), who)); };
    LAPILLI_CHECK_EQ(ask(one, "actio"), std::string("EXCUBITOR_FORBIDDEN"));
    LAPILLI_CHECK_EQ(ask(Json{{"site", "site-2"}, {"id", kJob}}), std::string("EXCUBITOR_REJECTED colab_site_not_registered"));
    LAPILLI_CHECK_EQ(ask(Json{{"site", "site-1"}, {"id", "../x"}}), std::string("EXCUBITOR_REJECTED colab_job_missing"));
    LAPILLI_CHECK_EQ(ask(file), std::string("EXCUBITOR_INVALID_ARGUMENT"));
}

// ----- Revisor's builds -----

namespace {

/** Revisor's folder with one request, and the peer that builds. Thread-safety: thread-safe. */
struct BuildSite {
    static constexpr const char* kRequest = "pr-head-run-1of1";
    test::MeshFixture mesh;
    operations::Approvals approvals;
    std::mutex mutex;
    std::vector<std::string> asked;
    federation::PeerCallResult answered;
    std::function<Json()> ingest = [] { return Json{{"classification", "passed"}}; };
    Json request = lapilli::json::parse(R"({"schema":"revisor.cloud-build.request/1","requestId":"pr-head-run-1of1","headSha":"","shardId":"1of1","runId":"run",
        "shard":{"index":0,"count":1},"nonce":"","pullRequest":{"id":"pr","number":1,"repository":"LUDIARS/Example"},"tests":["build"],
        "environment":{"os":"macos","arch":"arm64","toolchain":{"name":"clang","version":"17"}},
        "issuedAt":"2026-01-02T00:00:00.000Z","expiresAt":"2099-01-02T00:10:00.000Z","inputs":[]})");
    bool set_up = true;
    Entrance entrance{{rb::dispatch_chain_declaration()}};
    rb::DispatchChains builds{{entrance.chains.get(), &entrance.carriage,
                               [this](const std::string& id) { return set_up ? std::optional(rb::DispatchInput{id, mesh.dir.file("x"), mesh.dir.str(), "macos"}) : std::nullopt; },
                               {mesh.peers.get(),
                                [this](const federation::RemotePeer&, const federation::MeshClient::Call& call) {
                                    std::lock_guard guard(mutex);
                                    asked.push_back(call.method);
                                    return answered;
                                },
                                &approvals, portus::now_ms, [this](const std::string&, const std::string&, const std::string&) { return ingest(); }},
                               entrance.permitted(), [](int, const std::string&, const Json&) {}, kSoon, std::chrono::milliseconds(50)}};

    BuildSite() {
        mesh.add_peer("macos");
        request["headSha"] = std::string(40, 'a');
        request["nonce"] = std::string(32, 'b');
        // A day at most.
        const auto now = portus::now_ms();
        request["issuedAt"] = portus::iso_time(now - 1000);
        request["expiresAt"] = portus::iso_time(now + 600'000);
        request["inputs"].push_back(Json{{"path", "source.txt"}, {"size", 13}, {"sha256", lapilli::crypto::sha256_hex("build source\n")}, {"gitBlob", std::string(40, 'c')}});
        mesh.dir.write(std::string("x/requests/") + kRequest + ".json", lapilli::json::stringify(request));
        mesh.dir.write(std::string("x/outbox/") + kRequest + "/inputs/source.txt", "build source\n");
        answer("queued");
        entrance.open({builds.operation()});
    }
    ~BuildSite() {
        entrance.shut();
        builds.stop();
        entrance.close();
    }
    void answer(const std::string& status, const Json& error = nullptr) {
        std::lock_guard guard(mutex);
        answered.ok = true;
        answered.status = 200;
        answered.error.reset();
        answered.data = Json{{"operation", {{"id", rb::operation_id_of(kRequest)}, {"action", operations::kBuildAction}, {"status", status}, {"error", error}}}};
        if (status == "succeeded") {
            const Json result{{"requestId", kRequest}, {"headSha", request["headSha"]}, {"shardId", "1of1"}, {"nonce", request["nonce"]}, {"requestDigest", rb::digest_of(request)}};
            answered.data["artifact"] = Json{{"result", result}, {"log", lapilli::crypto::base64_encode("log")}};
        }
    }
    void silent() {
        std::lock_guard guard(mutex);
        answered = {};
        answered.error = "timeout";
    }
    int sent() {
        std::lock_guard guard(mutex);
        return static_cast<int>(std::ranges::count(asked, "POST"));
    }
    Json ended(const std::string& chain) { return entrance.ended(chain::kBuildDispatch, chain, Json{{"requestId", kRequest}}); }
};

} // namespace

LAPILLI_TEST("Revisor's build is sent once, followed, and handed over; the same request again only looks") {
    BuildSite site;
    (void)site.entrance.seen(chain::kBuildDispatch, "c-1", Json{{"requestId", BuildSite::kRequest}}, "revisor-build:running submit:running");
    LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kBuildDispatch, Entrance::with_ctx("c-2", Json{{"requestId", BuildSite::kRequest}}))), std::string("EXCUBITOR_BUSY"));
    site.answer("succeeded");
    const Json done = site.ended("c-1");
    LAPILLI_CHECK_EQ(shown(done), std::string("revisor-build submit ingest"));
    LAPILLI_CHECK_EQ(done["data"]["verdict"]["classification"], Json("passed"));
    site.ingest = [] { return Json{{"classification", "invalid"}}; };
    LAPILLI_CHECK_EQ(shown(site.ended("c-3")), std::string("revisor-build(child-failed) submit ingest(result-mismatch)"));
    site.ingest = []() -> Json { throw rb::BuildError("revisor_ingest_failed"); };
    LAPILLI_CHECK_EQ(shown(site.ended("c-4")), std::string("revisor-build(child-failed) submit ingest(ingest-failed)"));
    LAPILLI_CHECK_EQ(site.sent(), 1);
}

LAPILLI_TEST("a build nobody can tell about, one that failed, and one that cannot be sent") {
    {
        BuildSite site;
        site.silent();
        const Json lost = site.ended("c-1");
        LAPILLI_CHECK_EQ(shown(lost), std::string("revisor-build(child-failed) submit(unreachable)"));
        LAPILLI_CHECK_EQ(effect_of(lost, "submit"), std::string("unknown"));
        LAPILLI_CHECK_EQ(site.sent(), 1);
        site.answer("failed", "tests-not-run");
        const Json failed = site.ended("c-2");
        LAPILLI_CHECK_EQ(shown(failed), std::string("revisor-build(child-failed) submit(tests-not-run)"));
        LAPILLI_CHECK_EQ(effect_of(failed, "submit"), std::string("committed"));
        LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kBuildDispatch, Entrance::with_ctx("c-3", Json{{"requestId", "../x"}}))), std::string("EXCUBITOR_INVALID_ARGUMENT"));
        LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kBuildDispatch, Entrance::with_ctx("c-3", Json{{"requestId", BuildSite::kRequest}}), "actio")), std::string("EXCUBITOR_FORBIDDEN"));
        const Json none = site.entrance.ended(chain::kBuildDispatch, "c-3", Json{{"requestId", "none"}});
        LAPILLI_CHECK_EQ(shown(none), std::string("revisor-build(child-failed) submit(build-request-or-input-missing)"));
        LAPILLI_CHECK_EQ(effect_of(none, "submit"), std::string("none"));
        // The first chain sent this one: that its request is gone since says nothing of the build.
        std::filesystem::remove(lapilli::fs::from_utf8(site.mesh.dir.file(std::string("x/requests/") + BuildSite::kRequest + ".json")));
        const Json gone = site.ended("c-4");
        LAPILLI_CHECK_EQ(shown(gone), std::string("revisor-build(child-failed) submit(build-request-or-input-missing)"));
        LAPILLI_CHECK_EQ(effect_of(gone, "submit"), std::string("unknown"));
        site.set_up = false;
        LAPILLI_CHECK_EQ(refusal(site.entrance.ask(chain::kBuildDispatch, Entrance::with_ctx("c-5", Json{{"requestId", BuildSite::kRequest}}))), std::string("EXCUBITOR_REJECTED revisor_build_exchange_not_configured"));
    }
    {
        // Its input is not what the request says: found before anything is sent.
        BuildSite site;
        site.mesh.dir.write(std::string("x/outbox/") + BuildSite::kRequest + "/inputs/source.txt", "other source\n");
        const Json wrong = site.ended("c-1");
        LAPILLI_CHECK_EQ(shown(wrong), std::string("revisor-build(child-failed) submit(invalid-build-exchange-files)"));
        LAPILLI_CHECK_EQ(effect_of(wrong, "submit"), std::string("none"));
        LAPILLI_CHECK_EQ(site.sent(), 0);
    }
}
