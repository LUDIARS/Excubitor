// Domain: http-api
#include "backend/intrusion_routes.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <memory>
#include <optional>

namespace excubitor::backend {
namespace {

using lapilli::Json;

constexpr std::size_t kMostReportBytes = 1024 * 1024;

Json error_json(const char* error) {
    Json out = Json::object();
    out["error"] = error;
    return out;
}

struct Approval {
    std::string digest;
    std::string note;
};
std::optional<Approval> parse_approval(const Json& body) {
    using namespace zod;
    static const SchemaPtr kSchema = object({{"digest", string({.pattern = "^[a-f0-9]{64}$"})}, {"note", string()}}, true);
    Context context;
    const auto parsed = safe_parse(*kSchema, body, context);
    if (!parsed) return std::nullopt;
    Approval out{fields::text_or_empty(*parsed, "digest"), lapilli::text::js_trim(fields::text_or_empty(*parsed, "note"))};
    const std::size_t length = lapilli::text::js_length(out.note);
    return length >= 1 && length <= 500 ? std::optional(out) : std::nullopt;
}

LocalResponse approve(security_defense::Baseline& baseline, const Json& body, long long now) {
    const auto approval = parse_approval(body);
    if (!approval) return json_response(error_json("invalid_baseline_approval"), 400);
    if (!baseline.approve(approval->digest, approval->note, now)) return json_response(error_json("stale_or_incomplete_candidate"), 409);
    Json out = Json::object();
    out["approved"] = true;
    out["digest"] = approval->digest;
    return json_response(out);
}

} // namespace

void add_intrusion_routes(ApiRouter& router, intrusion::Runtime& runtime, std::function<long long()> now_ms) {
    router.add("GET", "/api/v1/intrusion", [&runtime](const ApiRequest&) { return json_response(runtime.status()); });
    // Without settings there are no such routes, here as in the Node backend.
    const auto running = [&runtime] { return runtime.defense() != nullptr; };
    router.add(
        "POST", "/api/v1/intrusion/verify",
        [&runtime](const ApiRequest&) {
            try {
                return json_response(runtime.verify());
            } catch (const std::exception&) {
                Json out = Json::object();
                out["state"] = "unverified";
                out["error"] = "coverage_verification_failed";
                return json_response(out, 502);
            }
        },
        running);
    router.add("GET", "/api/v1/intrusion/defense", [&runtime](const ApiRequest&) { return json_response(runtime.defense()->status()); }, running);
    router.add("GET", "/api/v1/intrusion/defense/reports", [&runtime](const ApiRequest&) { return json_response(runtime.defense()->reports()); }, running);
    router.add(
        "GET", "/api/v1/intrusion/defense/network",
        [&runtime](const ApiRequest& request) {
            const auto answer = runtime.defense()->network(request.query_value("day"));
            return answer ? json_response(*answer) : json_response(error_json("invalid_day"), 400);
        },
        running);
    // Paths of this machine are shown here only, for the person who approves.
    router.add(
        "GET", "/api/v1/intrusion/defense/baseline/candidate",
        [&runtime](const ApiRequest&) {
            Json out = Json::object();
            out["candidate"] = runtime.defense()->baseline().candidate();
            return json_response(out);
        },
        running);
    router.add(
        "POST", "/api/v1/intrusion/defense/baseline/approve",
        [&runtime, now_ms = std::move(now_ms)](const ApiRequest& request) { return approve(runtime.defense()->baseline(), request.json_or_null(), now_ms()); },
        running);
}

void add_security_report_routes(ApiRouter& router, SecurityReportDeps given) {
    const auto deps = std::make_shared<const SecurityReportDeps>(std::move(given));
    const auto refused = [deps](const std::string& code) -> std::optional<LocalResponse> {
        if (!security_reports::is_service_code(code)) return json_response(error_json("invalid_service"), 400);
        if (!deps->exists(code)) return json_response(error_json("not_found"), 404);
        return std::nullopt;
    };
    const auto report_json = [](Json report) {
        Json out = Json::object();
        out["report"] = std::move(report);
        return out;
    };
    router.add("GET", "/api/v1/services/:code/security-report", [deps, refused, report_json](const ApiRequest& request) {
        if (auto answer = refused(request.param("code"))) return std::move(*answer);
        try {
            return json_response(report_json(security_reports::ReportStore(deps->folder).latest(request.param("code"))));
        } catch (const std::exception&) {
            return json_response(error_json("report_read_failed"), 500);
        }
    });
    router.add("POST", "/api/v1/services/:code/security-report", [deps, refused, report_json](const ApiRequest& request) {
        if (auto answer = refused(request.param("code"))) return std::move(*answer);
        if (request.http.body.size() > kMostReportBytes) {
            LocalResponse large;
            large.status = 413;
            large.content_type = "text/plain;charset=UTF-8";
            large.body = "Payload Too Large";
            return large;
        }
        const auto input = security_reports::parse_input(request.json_or_null());
        if (!input) return json_response(error_json("invalid_report"), 400);
        try {
            return json_response(report_json(security_reports::ReportStore(deps->folder).save(request.param("code"), *input, deps->new_id(), deps->now_ms())), 201);
        } catch (const std::exception&) {
            return json_response(error_json("report_write_failed"), 500);
        }
    });
}

} // namespace excubitor::backend
