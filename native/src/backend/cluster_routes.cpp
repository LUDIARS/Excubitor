#include "backend/cluster_routes.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "garnet/users.hpp"
#include "local_postgres/roles.hpp"

namespace excubitor::backend {
namespace {

using lapilli::Json;

/** {rotate?: some of `names`}; nullopt: something else. */
std::optional<std::vector<std::string>> rotated(const ApiRequest& request, const std::vector<std::string>& names) {
    const auto schema = zod::object({{"rotate", zod::optional(zod::array(zod::enumeration(names), std::nullopt, names.size()))}}, true);
    zod::Context context;
    const auto body = zod::safe_parse(*schema, request.json_or_empty(), context);
    if (!body) return std::nullopt;
    std::vector<std::string> given;
    for (const Json& name : fields::list(*body, "rotate")) given.push_back(name.get<std::string>());
    return given;
}

LocalResponse invalid_body() { return json_response(Json{{"error", "invalid_body"}}, 400); }

} // namespace

LocalResponse OneAtATime::run(const std::string& operation, const std::function<Json()>& work, bool tell_result) {
    const std::unique_lock lock(busy_, std::try_to_lock);
    Json answer = Json::object();
    if (!lock) {
        answer["error"] = "busy";
        answer["message"] = "another " + name_ + " operation is running";
        return json_response(answer, 409);
    }
    Json told{{"operation", operation}};
    try {
        const Json result = work();
        if (tell_result) told["result"] = result;
        log_("excubitor." + name_, 30, name_ + " operation finished", told);
        return json_response(result);
    } catch (const std::exception& error) {
        told["message"] = error.what();
        log_("excubitor." + name_, 40, name_ + " operation failed", told);
        answer["error"] = "failed";
        answer["message"] = error.what();
        return json_response(answer, 500);
    }
}

void add_cluster_routes(ApiRouter& router, const ClusterRoutesDeps& deps) {
    const auto port_of = [port = deps.port](const std::string& code) { return [port, code] { return port(code); }; };

    local_postgres::SetupDeps postgres_deps;
    postgres_deps.vault = deps.vault;
    postgres_deps.port = port_of(local_postgres::kCode);
    postgres_deps.now_ms = deps.now_ms;
    const auto postgres = std::make_shared<local_postgres::Setup>(postgres_deps);
    const auto postgres_turn = std::make_shared<OneAtATime>("local-postgres", deps.log);
    std::vector<std::string> role_names;
    for (const auto& role : local_postgres::roles()) role_names.push_back(role.name);
    router.add("GET", "/api/v1/local-postgres", [postgres](const ApiRequest&) { return json_response(postgres->status()); });
    router.add("POST", "/api/v1/local-postgres/initialize", [postgres, postgres_turn](const ApiRequest&) {
        return postgres_turn->run("initialize", [&postgres] { return postgres->initialize(); });
    });
    router.add("POST", "/api/v1/local-postgres/roles", [postgres, postgres_turn, role_names](const ApiRequest& request) {
        const auto rotate = rotated(request, role_names);
        return rotate ? postgres_turn->run("roles", [&] { return postgres->apply_roles(*rotate); }) : invalid_body();
    });

    garnet::SetupDeps garnet_deps;
    garnet_deps.vault = deps.vault;
    garnet_deps.port = port_of(garnet::app().code);
    garnet_deps.now_ms = deps.now_ms;
    const auto kvs = std::make_shared<garnet::Setup>(garnet_deps);
    const auto kvs_turn = std::make_shared<OneAtATime>("garnet-app", deps.log);
    std::vector<std::string> user_names;
    for (const auto& user : garnet::app().users) user_names.push_back(user.name);
    router.add("GET", "/api/v1/garnet-app", [kvs](const ApiRequest&) { return json_response(kvs->status()); });
    router.add("POST", "/api/v1/garnet-app/users", [kvs, kvs_turn, user_names](const ApiRequest& request) {
        const auto rotate = rotated(request, user_names);
        return rotate ? kvs_turn->run("users", [&] { return kvs->apply_users(*rotate); }) : invalid_body();
    });

    const auto tests = std::make_shared<test_clusters::Setup>(test_clusters::SetupDeps{deps.vault, deps.port, deps.now_ms});
    const auto tests_turn = std::make_shared<OneAtATime>("test-clusters", deps.log);
    const std::vector<std::string> cluster_names{test_clusters::kPgTestCode, garnet::test().code};
    router.add("GET", "/api/v1/test-clusters", [tests](const ApiRequest&) { return json_response(tests->status()); });
    router.add("POST", "/api/v1/test-clusters/credentials", [tests, tests_turn, cluster_names](const ApiRequest& request) {
        const auto rotate = rotated(request, cluster_names);
        return rotate ? tests_turn->run("credentials", [&] { return tests->apply_credentials(*rotate); }) : invalid_body();
    });
}

} // namespace excubitor::backend
