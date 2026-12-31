// Domain: session-run
// The runner: what it may start, and one attempt from claim to result. The ledger, the clock and the product are fakes; the last
// tests start real processes.
#include "session_run/answer_text.hpp"
#include "session_run/cc_client.hpp"
#include "session_run/runner.hpp"
#include "supervisor/listener.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace excubitor::session_run;
using excubitor::test::TempDir;
using lapilli::Json;
using std::chrono::milliseconds;

namespace {

#ifdef _WIN32
const std::string kProgram = "C:/Tools/shot.exe";
const std::string kFolder = "C:/work";
const std::string kEndpoint = R"(\\.\pipe\excubitor-session-run-test)";
#else
const std::string kProgram = "/opt/tools/shot";
const std::string kFolder = "/work";
const std::string kEndpoint = "/tmp/excubitor-session-run-test.sock";
#endif
const std::string kSha(64, 'b');

Json product_json(const Json& more = Json::object()) {
    Json out{{"service", "ergo-studio"}, {"operation", "capture"}, {"profile", "cpu"}, {"executable", kProgram}, {"args", {"--date", "{input.date}", "--out=a/{input.frame}.png"}}, {"cwd", kFolder}};
    out.update(more);
    return out;
}
Json config_json(const Json& product = product_json(), const Json& more = Json::object()) {
    Json out{{"ccUrl", "http://127.0.0.1:11111"}, {"products", Json::array({product})}};
    out.update(more);
    return out;
}
Json order_json(const Json& more = Json::object()) {
    Json out{{"schemaVersion", 1}, {"attemptId", "e1-aa.bb"}, {"ledgerEpoch", "e1-aa"}, {"service", "ergo-studio"}, {"operation", "capture"}, {"profile", "cpu"}, {"target", "head-office"}};
    out.update(more);
    return out;
}

std::string refusal(const std::function<void()>& act) {
    try {
        act();
    } catch (const PlanError& error) {
        return error.what();
    }
    return {};
}

/** Ends when told, or when its time has come. */
struct FakeState {
    milliseconds steady{0};
    int starts = 0;
    int asked_to_stop = 0;
    std::optional<milliseconds> ends_at;
    long long exit_code = 0;
    bool obeys = true;
    std::optional<long long> left = 0;
    ProductStart seen;
};
class FakeProduct final : public Product {
public:
    explicit FakeProduct(FakeState& state) : state_(state) {}
    [[nodiscard]] long long pid() const override { return 4242; }
    std::optional<ProductExit> poll() override {
        if (stopped_) return ProductExit{};
        if (state_.ends_at && state_.steady >= *state_.ends_at) return ProductExit{state_.exit_code};
        return std::nullopt;
    }
    void ask_to_stop() override {
        ++state_.asked_to_stop;
        stopped_ = state_.obeys;
    }
    std::optional<long long> end_all(milliseconds) override { return state_.left; }

private:
    FakeState& state_;
    bool stopped_ = false;
};

struct Sent {
    std::string call;
    std::string bearer;
    Json body;
    milliseconds at;
};

struct World {
    FakeState product;
    std::vector<Sent> sent;
    std::vector<std::string> logs;
    /** Taken in order; the last one stays. */
    std::map<std::string, std::deque<CcAnswer>> answers;
    HealthSeen health{200, true};
    std::string sha256 = kSha;
    std::optional<milliseconds> stopping_at;
    bool start_fails = false;
    Json work;

    explicit World(const std::string& kind = "one-shot") {
        work = Json{{"kind", kind}, {"service", "ergo-studio"}, {"operation", "capture"}, {"profile", "cpu"}, {"input", Json{{"date", "2026-12-30"}, {"frame", 3}}}, {"timeLimitMs", 1200000}, {"cleanupMs", 60000}};
        granted();
        answers["report"] = {{200, R"({"ok":true,"accepted":true,"cancel":false})"}};
        answers["finish"] = {{200, R"({"ok":true,"status":"accepted"})"}};
        product.ends_at = std::chrono::seconds(100);
    }
    void granted() { answers["claim"] = {{200, Json{{"ok", true}, {"granted", true}, {"key", "the-key"}, {"work", work}}.dump()}}; }

    RunnerEnd run(const Json& entry = product_json()) {
        const auto config = parse_config(config_json(entry).dump());
        const auto order = parse_order(order_json().dump());
        RunnerPorts ports;
        ports.post = [this](const std::string& path, const std::string& bearer, const std::string& body) {
            const auto call = path.substr(path.rfind('/') + 1);
            sent.push_back({call, bearer, Json::parse(body), product.steady});
            auto& queue = answers.at(call);
            const auto answer = queue.front();
            if (queue.size() > 1) queue.pop_front();
            return answer;
        };
        ports.health = [this](const std::string&) { return health; };
        ports.start = [this](const ProductStart& start) -> std::unique_ptr<Product> {
            if (start_fails) throw std::runtime_error("ENOENT");
            ++product.starts;
            product.seen = start;
            return std::make_unique<FakeProduct>(product);
        };
        ports.digest = [this](const std::string&) { return sha256; };
        ports.wall_clock = [this] { return milliseconds(1798491600000) + product.steady; };
        ports.steady_clock = [this] { return product.steady; };
        ports.sleep = [this](milliseconds time) { product.steady += time; };
        ports.stopping = [this] { return stopping_at && product.steady >= *stopping_at; };
        ports.log = [this](const std::string& line) { logs.push_back(line); };
        return run_attempt(order, config.products[0], kSha, "", {{"PATH", "/bin"}, {"CONCORDIA_SECRET", "x"}}, ports, {}, files_dir);
    }
    std::string files_dir;
    [[nodiscard]] std::vector<Sent> calls(const std::string& name) const {
        std::vector<Sent> out;
        for (const auto& each : sent) {
            if (each.call == name) out.push_back(each);
        }
        return out;
    }
    [[nodiscard]] Json finished() const { return calls("finish").at(0).body; }
};

} // namespace

LAPILLI_TEST("the order names a product of this PC's list, and brings no command of its own") {
    const auto config = parse_config(config_json().dump());
    LAPILLI_CHECK(find_product(config, parse_order(order_json().dump())) != nullptr);
    LAPILLI_CHECK(find_product(config, parse_order(order_json({{"profile", "gpu"}}).dump())) == nullptr);
    for (const auto& more : {Json{{"executable", "/bin/sh"}}, Json{{"schemaVersion", 2}}, Json{{"attemptId", ""}}, Json{{"service", "a b"}}, Json{{"profile", 1}}}) {
        LAPILLI_CHECK(!refusal([&] { (void)parse_order(order_json(more).dump()); }).empty());
    }
    LAPILLI_CHECK(!refusal([] { (void)parse_order("[]"); }).empty());
}

LAPILLI_TEST("a list with a relative path, a script, a far health check or an unknown field is refused") {
    for (const auto& more : {Json{{"executable", "shot"}}, Json{{"executable", kFolder + "/shot.cmd"}}, Json{{"cwd", "."}}, Json{{"shell", true}}, Json{{"describe", {{"executableSha256", kSha}}}},
                             Json{{"health", {{"url", "http://192.168.0.2/health"}}}}, Json{{"health", {{"url", "http://127.0.0.1:1/"}, {"everySec", 0}}}}, Json{{"args", "--date"}}}) {
        LAPILLI_CHECK(!refusal([&] { (void)parse_config(config_json(product_json(more)).dump()); }).empty());
    }
    for (const char* url : {"http://192.168.0.2:1", "http://127.0.0.1:1/path", "https://user:pass@example.com", "ftp://127.0.0.1", ""}) {
        LAPILLI_CHECK(!refusal([&] { (void)parse_config(config_json(product_json(), {{"ccUrl", url}}).dump()); }).empty());
    }
    {
        auto local = config_json(product_json());
        local["workerEndpoint"] = kEndpoint;
        LAPILLI_CHECK(!refusal([&] { (void)parse_config(local.dump()); }).empty());  // not both
        local.erase("ccUrl");
        LAPILLI_CHECK_EQ(parse_config(local.dump()).worker_endpoint, kEndpoint);
        for (const char* bad : {"", "worker.sock", "http://127.0.0.1:1", R"(\\server\pipe\x)"}) {
            local["workerEndpoint"] = bad;
            LAPILLI_CHECK(!refusal([&] { (void)parse_config(local.dump()); }).empty());
        }
    }
    LAPILLI_CHECK_EQ(parse_config(config_json(product_json(), {{"ccUrl", "https://cc.example.com/"}}).dump()).cc_url, std::string("https://cc.example.com"));
    auto twice = config_json();
    twice["products"].push_back(product_json());
    LAPILLI_CHECK(!refusal([&] { (void)parse_config(twice.dump()); }).empty());
}

LAPILLI_TEST("the input goes into its places as whole values, and never becomes an option") {
    const auto entry = parse_config(config_json().dump()).products[0];
    LAPILLI_CHECK(make_arguments(entry, Json{{"date", "a b; rm"}, {"frame", 3}}) == (std::vector<std::string>{"--date", "a b; rm", "--out=a/3.png"}));
    LAPILLI_CHECK(make_arguments(entry, Json{{"date", true}, {"frame", "{input.date}"}}).at(2) == "--out=a/{input.date}.png");
    const auto loose = parse_config(config_json(product_json({{"args", {"--date", "{input.date?}", "x{input.frame?}y"}}})).dump()).products[0];
    LAPILLI_CHECK(make_arguments(loose, Json::object()) == (std::vector<std::string>{"--date", "", "xy"}));
    LAPILLI_CHECK(make_arguments(loose, Json{{"date", "a"}, {"frame", 1}}) == (std::vector<std::string>{"--date", "a", "x1y"}));
    LAPILLI_CHECK(!refusal([&] { (void)make_arguments(loose, Json{{"date", "--help"}}); }).empty());
    for (const auto& input : {Json{{"date", "x"}}, Json{{"date", "x"}, {"frame", 1}, {"more", 1}}, Json{{"date", "--help"}, {"frame", 1}}, Json{{"date", -3}, {"frame", 1}}, Json{{"date", "a\nb"}, {"frame", 1}},
                              Json{{"date", 1.5}, {"frame", 1}}, Json::array()}) {
        LAPILLI_CHECK(!refusal([&] { (void)make_arguments(entry, input); }).empty());
    }
}

LAPILLI_TEST("a long text of the input goes to a file, line breaks and all, and the argument is its path") {
    const auto with = [](const std::string& argument, const Json& more = Json::object()) {
        auto product = product_json({{"args", {"--task", argument, "{input.date}"}}, {"inputDir", kFolder + "/in"}});
        product.update(more);
        return config_json(product).dump();
    };
    const auto entry = parse_config(with("{inputFile.task}")).products[0];
    std::vector<std::pair<std::string, std::string>> kept;
    const KeepText keep = [&](const std::string& name, const std::string& text) { return kept.emplace_back(name, text), "/in/" + name + ".txt"; };
    const std::string text = "--first\n\tsecond {input.date}\n" + std::string(16000, 'x');
    LAPILLI_CHECK(make_arguments(entry, Json{{"task", text}, {"date", "today"}}, {}, keep) == (std::vector<std::string>{"--task", "/in/task.txt", "today"}));
    LAPILLI_CHECK(kept == (std::vector<std::pair<std::string, std::string>>{{"task", text}}));
    for (const auto& input : {Json{{"date", "x"}}, Json{{"task", 1}, {"date", "x"}}, Json{{"task", "x"}, {"date", "a\nb"}}}) {
        LAPILLI_CHECK(!refusal([&] { (void)make_arguments(entry, input, {}, keep); }).empty());
    }
    LAPILLI_CHECK(!refusal([&] { (void)make_arguments(entry, Json{{"task", "x"}, {"date", "x"}}); }).empty());
    for (const char* bad : {"{inputFile.../x}", "{inputFile.}", "--task={inputFile.task}", "{inputFile.a b}", "{inputFile.task", "{input.task}"}) {
        LAPILLI_CHECK(!refusal([&] { (void)parse_config(with(bad)); }).empty());
    }
    LAPILLI_CHECK(!refusal([&] { (void)parse_config(with("{inputFile.task}", {{"inputDir", "in"}})); }).empty());
    LAPILLI_CHECK(!refusal([&] { (void)parse_config(config_json(product_json({{"args", {"{inputFile.task}"}}})).dump()); }).empty());
}

LAPILLI_TEST("the product gets the system's names and what its entry gives, not the runner's own") {
    auto entry = parse_config(config_json(product_json({{"env", {{"Lang", "ja"}}}, {"passEnv", {"DISPLAY"}}})).dump()).products[0];
    const auto env = product_env(entry, {{"PATH", "/bin"}, {"LANG", "C"}, {"DISPLAY", ":0"}, {"CONCORDIA_SECRET", "x"}});
    LAPILLI_CHECK(env == (lapilli::process::EnvList{{"PATH", "/bin"}, {"DISPLAY", ":0"}, {"Lang", "ja"}}));
}

LAPILLI_TEST("one attempt: claim with the measured hash, reports in order, and the result") {
    World world;
    LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
    const auto claim = world.calls("claim").at(0);
    LAPILLI_CHECK_EQ(claim.bearer, std::string());
    LAPILLI_CHECK_EQ(claim.body.at("describe").at("executableSha256").get<std::string>(), kSha);
    LAPILLI_CHECK_EQ(claim.body.at("nonce").get<std::string>().size(), std::size_t{43});
    LAPILLI_CHECK_EQ(world.product.starts, 1);
    LAPILLI_CHECK_EQ(world.product.seen.args.at(1), std::string("2026-12-30"));
    LAPILLI_CHECK(world.product.seen.env == (lapilli::process::EnvList{{"PATH", "/bin"}}));
    const auto reports = world.calls("report");
    LAPILLI_CHECK_EQ(reports.size(), std::size_t{7});
    for (std::size_t i = 0; i < reports.size(); ++i) {
        LAPILLI_CHECK_EQ(reports[i].body.at("sequence").get<std::size_t>(), i + 1);
        LAPILLI_CHECK_EQ(reports[i].bearer, std::string("the-key"));
        LAPILLI_CHECK(!reports[i].body.contains("health"));
    }
    LAPILLI_CHECK_EQ(reports[0].body.at("observedAt").get<std::string>(), std::string("2026-12-28T21:00:00.000Z"));
    const auto done = world.finished();
    LAPILLI_CHECK_EQ(done.at("outcome").get<std::string>(), std::string("succeeded"));
    LAPILLI_CHECK_EQ(done.at("exitCode").get<int>(), 0);
    LAPILLI_CHECK(done.at("cleanup") == (Json{{"state", "clean"}, {"remaining", 0}}));
    LAPILLI_CHECK_EQ(world.product.asked_to_stop, 0);
    for (const auto& line : world.logs) LAPILLI_CHECK(line.find("the-key") == std::string::npos && line.find("2026-12-30") == std::string::npos);
}

LAPILLI_TEST("the product is told which step of which workflow run it is, and nothing outside a workflow") {
    World world;
    const auto told = [&] {
        std::string out;
        for (const auto& [name, value] : world.product.seen.env) {
            if (name.starts_with("CONCORDIA_WORKFLOW_")) out += name.substr(19) + "=" + value + ";";
        }
        return out;
    };
    (void)world.run();
    LAPILLI_CHECK_EQ(told(), std::string());
    World inside;
    inside.work["workflowAttempt"] = Json{{"workflowRunId", "run-1"}, {"nodeId", "build"}, {"attempt", 2}};
    inside.granted();
    (void)inside.run();
    world.product.seen = inside.product.seen;
    LAPILLI_CHECK_EQ(told(), std::string("RUN_ID=run-1;NODE_ID=build;ATTEMPT=2;"));
}

LAPILLI_TEST("nexus is told that the records of a step are complete, after the clean-up, and the result does not depend on it") {
    const auto entry = product_json(Json{{"harnessClose", Json{{"nexus", kProgram + "-nexus"}, {"store", kFolder}}}});
    const auto step = [](World& world) {
        world.work["workflowAttempt"] = Json{{"workflowRunId", "run-1"}, {"nodeId", "build"}, {"attempt", 2}};
        world.granted();
    };
    World outside;
    LAPILLI_CHECK(outside.run(entry) == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(outside.product.starts, 1);
    World inside;
    step(inside);
    LAPILLI_CHECK(inside.run(entry) == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(inside.product.starts, 2);
    LAPILLI_CHECK_EQ(inside.product.seen.executable, kProgram + "-nexus");
    LAPILLI_CHECK(inside.product.seen.args == (std::vector<std::string>{"harness", "close", "--store", kFolder}));
    LAPILLI_CHECK(std::ranges::count_if(inside.product.seen.env, [](const auto& each) { return each.first.starts_with("CONCORDIA_WORKFLOW_"); }) == 3);
    // Something is left, or cannot be counted: it may still be judged.
    for (const auto left : {std::optional<long long>(1), std::optional<long long>()}) {
        World world;
        step(world);
        world.product.left = left;
        (void)world.run(entry);
        LAPILLI_CHECK_EQ(world.product.starts, 1);
    }
    World lost;
    step(lost);
    lost.start_fails = true;
    LAPILLI_CHECK(lost.run(entry) == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(lost.finished().at("reason").get<std::string>(), std::string("product_did_not_start"));
    for (const auto& bad : {Json{{"nexus", kProgram}}, Json{{"nexus", "nexus"}, {"store", kFolder}}, Json{{"nexus", kProgram}, {"store", "store"}}, Json{{"nexus", kProgram + ".cmd"}, {"store", kFolder}}, Json{{"nexus", kProgram}, {"store", kFolder}, {"args", Json::array()}}}) {
        LAPILLI_CHECK(!refusal([&] { (void)parse_config(config_json(product_json(Json{{"harnessClose", bad}})).dump()); }).empty());
    }
}

LAPILLI_TEST("the answer of a product goes with its result, for people to read; what cannot be shown is named") {
    const TempDir dir;
    World world;
    world.files_dir = dir.file("files");
    const auto path = lapilli::fs::from_utf8(world.files_dir) / "answer.md";
    const auto told = [&](const std::string& text) {
        lapilli::fs::write_file(path, text);
        return answer_in(world.files_dir).value();
    };
    LAPILLI_CHECK(!answer_in(world.files_dir));
    LAPILLI_CHECK(!answer_in(""));
    LAPILLI_CHECK_EQ(told("1\r\n\t<b>答え</b>\x1b[31m"), (Json{{"text", "1\n\t<b>答え</b>\xEF\xBF\xBD[31m"}, {"bytes", 22}, {"cut", false}}));
    LAPILLI_CHECK_EQ(told(""), (Json{{"text", ""}, {"bytes", 0}, {"cut", false}}));
    LAPILLI_CHECK_EQ(told("\x82\xa0"), (Json{{"problem", "not_text"}}));
    LAPILLI_CHECK_EQ(told(std::string("a\0b", 3)), (Json{{"problem", "not_text"}}));
    LAPILLI_CHECK(!told(std::string(kMaxAnswerText, 'a')).at("cut").get<bool>());
    // Never half of a character, and still within the limit after what cannot be seen was replaced.
    std::string many;
    while (many.size() <= kMaxAnswerText) many += "あ";
    const auto cut = told(many);
    LAPILLI_CHECK_EQ(cut.at("text").get<std::string>(), many.substr(0, kMaxAnswerText / 3 * 3));
    LAPILLI_CHECK(cut.at("cut").get<bool>() && cut.at("bytes") == many.size());
    const auto grown = told(std::string(kMaxAnswerText, '\x01'));
    LAPILLI_CHECK(grown.at("cut").get<bool>() && grown.at("text").get<std::string>().size() == kMaxAnswerText / 3 * 3);
    (void)told("done");
    LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(world.finished().at("answer").at("text").get<std::string>(), std::string("done"));
    std::filesystem::remove(path);
    std::filesystem::create_directory(path);
    LAPILLI_CHECK_EQ(answer_in(world.files_dir).value(), (Json{{"problem", "unreadable"}}));
    World plain;
    LAPILLI_CHECK(plain.run() == RunnerEnd::recorded);
    LAPILLI_CHECK(!plain.finished().contains("answer"));
}

LAPILLI_TEST("without a permission nothing starts, and nothing is finished") {
    for (const auto& answer : {CcAnswer{200, R"({"ok":true,"granted":false,"reason":"already_claimed"})"}, CcAnswer{401, "{}"}, CcAnswer{403, "{}"}, CcAnswer{200, "not json"}}) {
        World world;
        world.answers["claim"] = {answer};
        LAPILLI_CHECK(world.run() == RunnerEnd::not_granted);
        LAPILLI_CHECK_EQ(world.sent.size(), std::size_t{1});
        LAPILLI_CHECK_EQ(world.product.starts, 0);
    }
    World world;
    world.answers["claim"] = {{0, "", false}};
    LAPILLI_CHECK(world.run() == RunnerEnd::not_granted);
    LAPILLI_CHECK(world.product.steady >= std::chrono::minutes(15));
    LAPILLI_CHECK_EQ(world.product.starts, 0);
}

LAPILLI_TEST("a lost claim is sent again with the same bits, and its time counts from the first that may have arrived") {
    World world;
    const auto granted = world.answers["claim"].front();
    world.answers["claim"] = {{0, "", false}, {503, "{}"}, {504, "{}"}, {0, "", true}, granted};
    world.product.ends_at.reset();
    LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
    const auto claims = world.calls("claim");
    LAPILLI_CHECK_EQ(claims.size(), std::size_t{5});
    for (const auto& claim : claims) LAPILLI_CHECK(claim.body == claims[0].body);
    const auto done = world.calls("finish").at(0);
    LAPILLI_CHECK_EQ(done.body.at("reason").get<std::string>(), std::string("time_limit"));
    LAPILLI_CHECK(done.at >= claims[2].at + std::chrono::seconds(1200) && done.at < claims[3].at + std::chrono::seconds(1200));
    LAPILLI_CHECK_EQ(world.product.starts, 1);
}

LAPILLI_TEST("work that is not the ordered one is not started, and a changed executable neither") {
    World other;
    other.work["operation"] = "publish";
    other.granted();
    LAPILLI_CHECK(other.run() == RunnerEnd::not_granted);
    LAPILLI_CHECK_EQ(other.product.starts, 0);
    LAPILLI_CHECK_EQ(other.finished().at("reason").get<std::string>(), std::string("work_mismatch"));
    World changed;
    changed.sha256 = std::string(64, 'c');
    LAPILLI_CHECK(changed.run() == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(changed.product.starts, 0);
    LAPILLI_CHECK(!changed.finished().at("productStarted").get<bool>());
    LAPILLI_CHECK(changed.finished().at("exitCode").is_null());
    World broken;
    broken.start_fails = true;
    LAPILLI_CHECK(broken.run() == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(broken.finished().at("reason").get<std::string>(), std::string("product_did_not_start"));
}

LAPILLI_TEST("a cut line does not stop the product, and the result is sent again unchanged until it is taken") {
    World world;
    world.answers["report"] = {{0, ""}, {503, "{}"}};
    world.answers["finish"] = {{0, "", false}, {504, "{}"}, {503, "{}"}, {200, R"({"ok":true,"status":"duplicate"})"}};
    LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(world.product.asked_to_stop, 0);
    const auto finishes = world.calls("finish");
    LAPILLI_CHECK_EQ(finishes.size(), std::size_t{4});
    for (const auto& finish : finishes) LAPILLI_CHECK(finish.body == finishes[0].body);
    World gone;
    gone.answers["finish"] = {{0, "", false}};
    LAPILLI_CHECK(gone.run() == RunnerEnd::not_recorded);
    LAPILLI_CHECK(gone.product.steady >= std::chrono::hours(6));
    World refused;
    refused.answers["finish"] = {{200, R"({"ok":true,"status":"rejected","reason":"run_over"})"}};
    LAPILLI_CHECK(refused.run() == RunnerEnd::not_recorded);
}

LAPILLI_TEST("a result that the worker Cc keeps is recorded, and is not sent again") {
    World world;
    world.answers["finish"] = {{503, ""}, {202, R"({"ok":true,"status":"kept"})"}};
    LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(world.calls("finish").size(), std::size_t{2});
}

LAPILLI_TEST("the worker Cc's endpoint: the call, the key and the body arrive, and a silent or absent one is told apart") {
    const auto nobody = post_to_worker(kEndpoint + "-none", "/v1/session-runs/attempts/claim", "", "{}");
    LAPILLI_CHECK_EQ(nobody.status, 0);
    LAPILLI_CHECK(!nobody.maybe_arrived);
    const auto listener = excubitor::supervisor::listen_endpoint(kEndpoint);
    std::vector<std::string> heard;
    std::thread server([&] {
        for (const bool answers : {true, false}) {
            const auto stream = listener->accept();
            std::string line;
            while (line.find('\n') == std::string::npos) line += stream->read_some().value_or("\n");
            heard.push_back(line);
            if (answers) (void)stream->write_all("{\"status\":409,\"body\":\"{\\\"error\\\":\\\"x\\\"}\"}\n");
            // The peer reads before this end is closed.
            if (answers) (void)stream->read_some();
        }
    });
    const auto answer = post_to_worker(kEndpoint, "/v1/session-runs/attempts/finish", "the-key", "{\"a\":1}");
    const auto silent = post_to_worker(kEndpoint, "/v1/session-runs/attempts/report", "the-key", "{}");
    server.join();
    LAPILLI_CHECK_EQ(answer.status, 409);
    LAPILLI_CHECK_EQ(answer.body, std::string(R"({"error":"x"})"));
    LAPILLI_CHECK_EQ(Json::parse(heard.at(0)), (Json{{"contract", "cc-worker-door/1"}, {"call", "finish"}, {"proof", "the-key"}, {"body", "{\"a\":1}"}}));
    LAPILLI_CHECK_EQ(silent.status, 0);
    LAPILLI_CHECK(silent.maybe_arrived);
}

LAPILLI_TEST("a cancel, a refused report and the PC's own end stop the product and say why") {
    struct Case {
        CcAnswer report;
        std::optional<milliseconds> stopping_at;
        std::string outcome;
        std::string reason;
    };
    for (const auto& each : {Case{{200, R"({"ok":true,"accepted":true,"cancel":true})"}, {}, "cancelled", "cancel_requested"},
                             Case{{200, R"({"ok":true,"accepted":false,"reason":"run_over","cancel":true})"}, {}, "failed", "report_refused"}, Case{{401, "{}"}, {}, "failed", "report_refused"},
                             Case{{200, R"({"ok":true,"accepted":true,"cancel":false})"}, std::chrono::seconds(20), "failed", "runner_stopped"}}) {
        World world;
        world.answers["report"] = {each.report};
        world.stopping_at = each.stopping_at;
        LAPILLI_CHECK(world.run() == RunnerEnd::recorded);
        LAPILLI_CHECK_EQ(world.product.asked_to_stop, 1);
        LAPILLI_CHECK_EQ(world.finished().at("outcome").get<std::string>(), each.outcome);
        LAPILLI_CHECK_EQ(world.finished().at("reason").get<std::string>(), each.reason);
        LAPILLI_CHECK(world.finished().at("exitCode").is_null());
    }
    World ending;
    ending.stopping_at = std::chrono::seconds(20);
    ending.answers["finish"] = {{0, "", false}};
    LAPILLI_CHECK(ending.run() == RunnerEnd::not_recorded);
    LAPILLI_CHECK(ending.product.steady < std::chrono::seconds(100));
}

LAPILLI_TEST("what is left is told as it was counted, also when it could not be") {
    World left;
    left.product.left = 2;
    LAPILLI_CHECK(left.run() == RunnerEnd::recorded);
    LAPILLI_CHECK(left.finished().at("cleanup") == (Json{{"state", "leftover"}, {"remaining", 2}}));
    World unknown;
    unknown.product.left.reset();
    unknown.product.exit_code = 3;
    LAPILLI_CHECK(unknown.run() == RunnerEnd::recorded);
    LAPILLI_CHECK(unknown.finished().at("cleanup") == (Json{{"state", "unknown"}, {"remaining", nullptr}}));
    LAPILLI_CHECK_EQ(unknown.finished().at("exitCode").get<int>(), 3);
    LAPILLI_CHECK_EQ(unknown.finished().at("reason").get<std::string>(), std::string("exit_code"));
}

LAPILLI_TEST("a service serves until its time is up; one that ends earlier has failed") {
    const auto entry = product_json({{"health", {{"url", "http://127.0.0.1:8080/health"}, {"everySec", 10}}}});
    World world("service");
    world.product.ends_at.reset();
    LAPILLI_CHECK(world.run(entry) == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(world.finished().at("outcome").get<std::string>(), std::string("succeeded"));
    LAPILLI_CHECK_EQ(world.product.asked_to_stop, 1);
    const auto last = world.calls("report").back();
    LAPILLI_CHECK(last.at >= std::chrono::seconds(1200));
    LAPILLI_CHECK(last.body.at("health") == (Json{{"httpStatus", 200}, {"ok", true}}));
    LAPILLI_CHECK_EQ(last.body.at("product").at("state").get<std::string>(), std::string("ready"));
    World sick("service");
    sick.health = {200, false};
    LAPILLI_CHECK(sick.run(entry) == RunnerEnd::recorded);
    LAPILLI_CHECK_EQ(sick.calls("report").at(0).body.at("product").at("state").get<std::string>(), std::string("starting"));
    LAPILLI_CHECK_EQ(sick.finished().at("reason").get<std::string>(), std::string("service_exited"));
    LAPILLI_CHECK(says_ok(R"({"ok":true})") && !says_ok(R"({"ok":"true"})") && !says_ok("[]") && !says_ok("ok"));
}

namespace {

#ifdef _WIN32
ProductStart shell(const std::string& text) { return {"C:/Windows/System32/cmd.exe", {"/d", "/c", text}, "C:/", lapilli::process::current_environment(), {}}; }
const std::string kLong = "ping -n 60 127.0.0.1 >NUL";
#else
ProductStart shell(const std::string& text) { return {"/bin/sh", {"-c", text}, "/", {{"PATH", "/usr/bin:/bin"}, {"GIVEN", "yes"}}, {}}; }
const std::string kLong = "sleep 60";
#endif

std::optional<ProductExit> wait_for(Product& product) {
    for (int i = 0; i < 500; ++i) {
        if (const auto exit = product.poll()) return exit;
        std::this_thread::sleep_for(milliseconds(20));
    }
    return std::nullopt;
}

} // namespace

LAPILLI_TEST("a real process: its exit code, and a start that fails is an exception") {
    if (!can_count_processes()) return;
    const auto product = start_product(shell("exit 7"));
    const auto exit = wait_for(*product);
    LAPILLI_CHECK(exit && exit->code == 7);
    LAPILLI_CHECK(product->end_all(std::chrono::seconds(5)) == 0);
    bool failed = false;
    try {
        (void)start_product({kProgram, {}, shell("").cwd, {}, {}});
    } catch (const std::runtime_error&) {
        failed = true;
    }
    LAPILLI_CHECK(failed);
}

LAPILLI_TEST("a real process that is still running is ended") {
    if (!can_count_processes()) return;
    const auto product = start_product(shell(kLong));
    LAPILLI_CHECK(!product->poll());
    product->ask_to_stop();
    LAPILLI_CHECK(product->end_all(std::chrono::seconds(10)) == 0);
    LAPILLI_CHECK(wait_for(*product).has_value());
}

#ifdef __linux__
LAPILLI_TEST("what a product leaves behind is found and ended, also in a session of its own") {
    TempDir dir;
    auto start = shell("setsid sh -c 'trap \"\" TERM; sleep 60' & sleep 60 & echo \"$GIVEN\"; exit 0");
    start.log_file = dir.file("out.log");
    const auto product = start_product(start);
    const auto exit = wait_for(*product);
    LAPILLI_CHECK(exit && exit->code == 0);
    // They hold on when nothing is done about it.
    LAPILLI_CHECK(product->end_all(milliseconds(0)).value_or(0) >= 2);
    LAPILLI_CHECK(product->end_all(std::chrono::seconds(10)) == 0);
    LAPILLI_CHECK_EQ(lapilli::fs::read_file_or_throw(dir.file("out.log"), 100), std::string("yes\n"));
}
#endif
