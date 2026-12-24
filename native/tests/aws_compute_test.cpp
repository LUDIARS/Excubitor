// Domain: compute
// Stage 6d: the computing jobs on AWS. fixtures/aws-compute.json is a whole session with the Node version and a made-up AWS
// (scripts/native/make-aws-compute-fixtures.ts): here the C++ one gets the same requests and the same answers from AWS, and
// must ask AWS the same, signature included.
#include "backend/aws_compute_routes.hpp"
#include "db/excubitor_schema.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <map>
#include <memory>

using namespace excubitor;
using namespace excubitor::aws_compute;
using lapilli::Json;
namespace json = lapilli::json;

namespace {

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
    return text;
}

/** The fixture with the letters of the made-up key names put back. */
const Json& fixture() {
    static const Json kFixture = [] {
        const std::string text = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(std::string(EXCUBITOR_NATIVE_FIXTURES) + "/aws-compute.json"), 16u << 20);
        return json::parse(replaced(replaced(text, "<ak>", std::string("AK") + "IA"), "<as>", std::string("AS") + "IA"));
    }();
    return kFixture;
}

backend::ApiRouterOptions router_options() {
    backend::ApiRouterOptions options;
    options.new_id = [] { return std::string("request"); };
    options.now_ms = [] { return 0LL; };
    options.log = [](int, const std::string&, const Json&) {};
    return options;
}

struct Session {
    test::TempDir dir;
    std::unique_ptr<db::SharedDatabase> database;
    long long now = fixture()["now"].get<long long>();
    Json values = Json::object();
    bool allow_launch = true;
    int ids = 0;
    /** What AWS is about to be asked, and answers. */
    std::vector<Json> expected;
    std::string wrong;
    std::string remote = "127.0.0.1";
    std::unique_ptr<backend::AwsCompute> compute;
    backend::ApiRouter router{router_options()};

    Session() {
        {
            db::Database created(dir.file("excubitor.sqlite"), true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(dir.file("excubitor.sqlite"));
        backend::AwsComputeOptions options;
        options.database = database.get();
        options.vault = [this](const std::vector<std::string>& names) {
            Json stored = Json::object();
            for (const auto& name : names) {
                if (values.contains(name)) stored[name] = values[name];
            }
            return stored;
        };
        options.transport = [this](const lapilli::http::ClientRequest& request) { return aws(request); };
        options.allow_launch = [this] { return allow_launch; };
        options.now_ms = [this] { return now; };
        options.new_id = [this] {
            const std::string number = std::to_string(++ids);
            return "00000000-0000-4000-8000-" + std::string(12 - number.size(), '0') + number;
        };
        options.log = [](int, const std::string&, const Json&) {};
        compute = std::make_unique<backend::AwsCompute>(std::move(options));
        compute->add_routes(router);
    }

    lapilli::http::ClientResponse aws(const lapilli::http::ClientRequest& request) {
        std::map<std::string, std::string> headers(request.headers.begin(), request.headers.end());
        const std::string asked = request.method + " " + request.url + " " + Json(headers).dump() + " " + request.body;
        if (expected.empty()) {
            wrong += "asked too often: " + asked + "\n";
            throw std::runtime_error("not in the session");
        }
        const Json entry = expected.front();
        expected.erase(expected.begin());
        std::map<std::string, std::string> wanted;
        const Json& given = entry["headers"];
        for (const auto& [name, value] : given.items()) wanted[name] = value.get<std::string>();
        const std::string want = "POST " + entry["url"].get<std::string>() + " " + Json(wanted).dump() + " " + entry["body"].get<std::string>();
        if (asked != want) wrong += "asked " + asked + "\nnot   " + want + "\n";
        if (entry["status"] == 0) throw lapilli::http::FetchError(lapilli::http::FetchErrorKind::connect, "lost");
        lapilli::http::ClientResponse response;
        response.status = entry["status"].get<int>();
        response.body = entry["answer"].get<std::string>();
        return response;
    }

    backend::LocalResponse ask(const std::string& method, const std::string& path, const std::string& body = "") {
        backend::LocalRequest request;
        request.method = method;
        request.target = "/api/v1/aws-compute" + path;
        const std::size_t mark = request.target.find('?');
        request.path = request.target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : request.target.substr(mark + 1);
        request.body = body;
        request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        request.remote_address = remote;
        auto answer = router.handle(request);
        if (!answer) throw std::runtime_error("no route for " + method + " " + path);
        return std::move(*answer);
    }

    Json rows() {
        return database->with([](db::Database& db) {
            return db.objects("SELECT id, submission, release, resource_id, observation, issue, inputs, next_check_at FROM aws_compute_jobs ORDER BY created_at, id");
        });
    }
};

Json element_json(const XmlElement& element) {
    Json value = Json::object();
    value["name"] = element.name;
    Json children = Json::array();
    for (const auto& item : element.children) children.push_back(element_json(item));
    value["children"] = std::move(children);
    value["value"] = element.value;
    return value;
}

} // namespace

LAPILLI_TEST("a session with AWS goes as in the Node version, step by step") {
    Session session;
    std::map<std::string, Json> known;
    int number = 0;
    const Json& steps = fixture()["steps"];
    for (const Json& step : steps) {
        ++number;
        const std::string where = "step " + std::to_string(number) + ": ";
        if (step.contains("set")) {
            const Json& change = step["set"];
            if (change.contains("advance")) session.now += change["advance"].get<long long>();
            if (change.contains("values")) session.values = change["values"];
            if (change.contains("allow_launch")) session.allow_launch = change["allow_launch"].get<bool>();
            continue;
        }
        const Json& aws = step["aws"];
        session.expected.assign(aws.begin(), aws.end());
        session.wrong.clear();
        if (step.contains("api")) {
            const Json& api = step["api"];
            const auto answer = session.ask(api["method"].get<std::string>(), api["path"].get<std::string>(), api["body"].is_null() ? "" : api["body"].get<std::string>());
            LAPILLI_CHECK_EQ(where + std::to_string(answer.status) + " " + answer.body, where + std::to_string(api["status"].get<int>()) + " " + api["answer"].get<std::string>());
        } else {
            session.compute->step();
            Json changed = Json::array();
            const Json rows = session.rows();
            for (const Json& row : rows) {
                Json& before = known[row["id"].get<std::string>()];
                if (before != row) changed.push_back(row);
                before = row;
            }
            LAPILLI_CHECK_EQ(where + changed.dump(), where + step["turn"].dump());
        }
        LAPILLI_CHECK_EQ(where + session.wrong, where);
        LAPILLI_CHECK_EQ(where + std::to_string(session.expected.size()) + " left", where + "0 left");
    }
}

LAPILLI_TEST("XML is read as in the Node version, and refused as there") {
    const Json& documents = fixture()["documents"];
    for (const Json& document : documents) {
        const std::string text = document["text"].get<std::string>();
        std::string seen = "null";
        try {
            seen = element_json(parse_aws_xml(text)).dump();
        } catch (const std::exception&) {
            // Refused.
        }
        LAPILLI_CHECK_EQ(text + " -> " + seen, text + " -> " + document["element"].dump());
    }
}

LAPILLI_TEST("only a whole and sensible key counts as one") {
    const Json& vaults = fixture()["vaults"];
    int number = 0;
    for (const Json& vault : vaults) {
        ++number;
        const CredentialSource source([&vault](const std::vector<std::string>&) { return vault["values"]; }, {}, [] { return 0LL; });
        LAPILLI_CHECK_EQ(std::to_string(number) + (source.configured() ? " yes" : " no"), std::to_string(number) + (vault["configured"].get<bool>() ? " yes" : " no"));
    }
    const CredentialSource broken([](const std::vector<std::string>&) -> Json { throw std::runtime_error("sealed"); }, {}, [] { return 0LL; });
    LAPILLI_CHECK(!broken.configured());
}

LAPILLI_TEST("only a program on this machine is answered") {
    Session session;
    LAPILLI_CHECK_EQ(session.ask("GET", "/targets").status, 200);
    session.remote = "192.0.2.1";
    const auto refused = session.ask("GET", "/targets");
    LAPILLI_CHECK_EQ(refused.status, 403);
    LAPILLI_CHECK(refused.body.find("loopback_required") != std::string::npos);
}

LAPILLI_TEST("a launch is given up for certain only when AWS says so") {
    LAPILLI_CHECK(is_definite_launch_rejection(AwsLaunchRejected()));
    LAPILLI_CHECK(is_definite_launch_rejection(AwsResponseError(400, "ExpiredToken")));
    LAPILLI_CHECK(!is_definite_launch_rejection(AwsResponseError(400, "RequestLimitExceeded")));
    LAPILLI_CHECK(!is_definite_launch_rejection(AwsResponseError(503, "Unsupported")));
    LAPILLI_CHECK(!is_definite_launch_rejection(std::runtime_error("lost")));
}
