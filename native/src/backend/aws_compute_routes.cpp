// Domain: http-api
#include "backend/aws_compute_routes.hpp"

#include "backend/operation_routes.hpp"
#include "common/json_fields.hpp"

#include <lapilli/js_math.hpp>

namespace excubitor::backend {
namespace {

using lapilli::Json;

constexpr std::size_t kMaxBody = 128 * 1024;

LocalResponse refused(const std::string& error, int status) { return json_response(Json{{"error", error}}, status); }

Json body_of(const ApiRequest& request) { return lapilli::json::try_parse(request.http.body).value_or(Json(nullptr)); }

/** z.coerce.number().int().min(min).max(max).default(fallback) */
std::optional<long long> whole_number(const ApiRequest& request, const char* name, long long min, long long max, long long fallback) {
    const auto given = request.query_value(name);
    if (!given) return fallback;
    const double value = lapilli::js_math::js_to_number(*given);
    if (!lapilli::js_math::js_is_integer(value) || value < static_cast<double>(min) || value > static_cast<double>(max)) return std::nullopt;
    return static_cast<long long>(value);
}

} // namespace

AwsCompute::AwsCompute(AwsComputeOptions options)
    : options_(std::move(options)),
      registry_(*options_.database, options_.new_id),
      journal_(*options_.database, options_.new_id),
      credentials_(options_.vault, options_.transport, options_.now_ms),
      worker_(journal_, registry_, [this](const Json& target) { return aws_compute::make_provider(credentials_.protocol(fields::text_or_empty(target, "region")), target); }, options_.now_ms),
      sweep_(registry_, journal_, [this](const Json& target) { return aws_compute::make_provider(credentials_.protocol(fields::text_or_empty(target, "region")), target); }, options_.now_ms),
      loop_({[this] { step(); }, [] { return std::chrono::seconds(1); },
             // Why is left out: it may hold what AWS or the Vault said.
             [this](const std::string&) { options_.log(50, "AWS compute lifecycle tick failed", Json::object()); }, std::chrono::seconds(1)}) {}

void AwsCompute::step() {
    worker_.step(options_.allow_launch);
    sweep_.step();
}

LocalResponse AwsCompute::put_target(const ApiRequest& request) {
    std::vector<std::string> problems;
    const auto target = aws_compute::parse_target(body_of(request), &problems);
    if (!target) return json_response(Json{{"error", "invalid_target"}, {"fields", problems}}, 400);
    if (fields::text(*target, "id") != request.param("id")) return refused("target_id_mismatch", 400);
    const std::string outcome = registry_.put(*target);
    return outcome == "saved" ? json_response(Json{{"target", *target}}) : refused(outcome, 409);
}

LocalResponse AwsCompute::submit(const ApiRequest& request) {
    if (!options_.allow_launch()) return refused("launch_disabled", 503);
    const auto job = aws_compute::parse_submit(body_of(request));
    if (!job) return refused("invalid_job", 400);
    const auto reserved = journal_.reserve(*job, options_.now_ms(), credentials_.configured());
    if (reserved.job) return json_response(aws_compute::job_receipt(*reserved.job), reserved.created ? 202 : 200);
    if (reserved.error == "credentials_unavailable") return refused(reserved.error, 503);
    if (reserved.error == "runner_not_found" || reserved.error == "target_not_found") return refused(reserved.error, 404);
    if (reserved.error == "target_busy" || reserved.error == "job_conflict") return refused(reserved.error, 409);
    return refused(reserved.error, 400);
}

LocalResponse AwsCompute::list_jobs(const ApiRequest& request) {
    const std::string active = request.query_value("active").value_or("false");
    const auto limit = whole_number(request, "limit", 1, 100, 50);
    const auto offset = whole_number(request, "offset", 0, 1'000'000, 0);
    if ((active != "true" && active != "false") || !limit || !offset) return refused("invalid_query", 400);
    Json jobs = Json::array();
    for (const auto& job : journal_.list(active == "true", *limit, *offset)) jobs.push_back(aws_compute::job_receipt(job));
    return json_response(Json{{"jobs", std::move(jobs)}});
}

void AwsCompute::add_routes(ApiRouter& router) {
    const auto add = [&router](const char* method, const std::string& path, std::function<LocalResponse(const ApiRequest&)> answer) {
        router.add(method, "/api/v1/aws-compute" + path, [answer = std::move(answer)](const ApiRequest& request) {
            if (!is_loopback_request(request.http)) return refused("loopback_required", 403);
            try {
                return request.http.body.size() > kMaxBody ? refused("payload_too_large", 413) : answer(request);
            } catch (const std::exception&) {
                return refused("aws_compute_internal_error", 500);
            }
        });
    };
    add("GET", "/targets", [this](const ApiRequest&) {
        return json_response(Json{{"targets", registry_.list()}, {"owner", registry_.owner()}, {"credentials", Json{{"configured", credentials_.configured()}}}});
    });
    add("PUT", "/targets/:id", [this](const ApiRequest& request) { return put_target(request); });
    add("DELETE", "/targets/:id", [this](const ApiRequest& request) {
        const std::string outcome = registry_.remove(request.param("id"));
        if (outcome != "deleted") return refused(outcome, outcome == "target_busy" ? 409 : 404);
        LocalResponse none;
        none.status = 204;
        none.content_type.clear();
        return none;
    });
    add("GET", "/orphans", [this](const ApiRequest&) { return json_response(Json{{"sweep", sweep_.report()}}); });
    add("POST", "/jobs", [this](const ApiRequest& request) { return submit(request); });
    add("GET", "/jobs", [this](const ApiRequest& request) { return list_jobs(request); });
    add("GET", "/jobs/:id", [this](const ApiRequest& request) {
        const auto job = journal_.get(request.param("id"));
        return job ? json_response(aws_compute::job_receipt(*job)) : refused("job_not_found", 404);
    });
    add("POST", "/jobs/:id/cancel", [this](const ApiRequest& request) {
        const auto job = journal_.request_stop(request.param("id"), options_.now_ms());
        return job ? json_response(aws_compute::job_receipt(*job), job->release == "requested" ? 202 : 200) : refused("job_not_found", 404);
    });
}

} // namespace excubitor::backend
