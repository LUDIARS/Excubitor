// Domain: http-api
#include "backend/colab_routes.hpp"

#include "backend/operation_routes.hpp"
#include "colab/files.hpp"
#include "common/json_fields.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace excubitor::backend {
namespace {

using lapilli::Json;

constexpr std::size_t kMaxAnswer = 32 * 1024;
constexpr const char* kBinary = "application/octet-stream";

LocalResponse refused(int status, const std::string& error) { return json_response(Json{{"error", error}}, status); }
LocalResponse no_job() { return refused(404, "colab_job_missing"); }
LocalResponse shown(const std::optional<colab::Job>& job) { return job ? json_response(job->receipt()) : no_job(); }

LocalResponse file_response(std::string bytes, const Json& file) {
    LocalResponse response;
    response.content_type = kBinary;
    response.headers = {{"x-artifact-sha256", fields::text_or_empty(file, "sha256")}};
    response.body = std::move(bytes);
    return response;
}

/** new URL(base_url) as an origin and nothing more. */
std::string https_origin(const std::string& address) {
    const auto url = lapilli::url::parse(address);
    if (!url || url->protocol != "https:" || url->pathname != "/" || !url->search.empty() || !url->hash.empty() || !url->username.empty() || !url->password.empty()) {
        throw std::runtime_error("invalid_colab_peer_origin");
    }
    return url->origin();
}

/** The file the site sent, when its headers name it and the digest is right. */
LocalResponse checked_file(const lapilli::http::ClientResponse& answer, const std::string& name) {
    const std::string size = answer.header("content-length").value_or("");
    const bool counted = !size.empty() && std::all_of(size.begin(), size.end(), [](char c) { return c >= '0' && c <= '9'; });
    Json given = Json::object();
    given["name"] = name;
    given["bytes"] = counted ? lapilli::js_math::js_to_number(size) : -1;
    given["sha256"] = answer.header("x-artifact-sha256").value_or("");
    const auto expected = colab::parse_artifact(given);
    if (!expected || answer.header("content-type") != kBinary) throw std::runtime_error("colab_peer_invalid_artifact_headers");
    if (!colab::is_artifact(answer.body, *expected)) throw std::runtime_error("colab_peer_artifact_digest_mismatch");
    LocalResponse response = file_response(answer.body, *expected);
    response.headers.insert(response.headers.begin(), {"content-disposition", "attachment; filename=\"" + name + "\""});
    return response;
}

} // namespace

Colab::Colab(ColabOptions options)
    : options_(std::move(options)),
      journal_(*options_.database, options_.new_id),
      runner_({&journal_, options_.run, fields::member(options_.settings, "colab") != nullptr ? options_.settings["colab"] : Json(nullptr), options_.allow_launch,
               options_.now_ms, options_.log}) {}

LocalResponse Colab::ask_site(const federation::RemotePeer& peer, const char* action, const std::string& suffix, const std::optional<Json>& payload,
                              const std::string& file) const {
    try {
        const std::string origin = https_origin(peer.base_url);
        federation::MeshClient::Call call;
        call.method = payload ? "POST" : "GET";
        call.path = colab::kMeshJobs + suffix;
        call.action = action;
        call.resource = colab::kResource;
        if (payload) call.body = lapilli::json::stringify(*payload);
        lapilli::http::ClientRequest request;
        request.method = call.method;
        request.url = origin + call.path;
        request.headers = options_.client->request_headers(peer, call);
        request.body = call.body;
        request.redirect = lapilli::http::RedirectMode::error;
        request.max_body = file.empty() ? kMaxAnswer : colab::size_limit(file);
        request.user_agent = "excubitor";
        const auto answer = options_.fetch(request);
        if (answer.ok() && !file.empty()) return checked_file(answer, file);
        if (answer.body.size() > kMaxAnswer || !lapilli::text::is_valid_utf8(answer.body)) throw std::runtime_error("peer_body_invalid");
        const Json value = lapilli::json::parse(answer.body);
        if (!answer.ok()) return json_response(colab::parse_peer_error(value).value_or(Json{{"error", "colab_site_rejected"}}), answer.status);
        const auto checked = std::string(action) == colab::kCollect ? colab::parse_manifest(value) : colab::parse_receipt(value);
        if (!checked) throw std::runtime_error("peer_body_invalid");
        return json_response(*checked, answer.status);
    } catch (const std::exception&) {
        return refused(502, "colab_site_response_unverified");
    }
}

std::optional<federation::RemotePeer> Colab::led_site(const std::string& id) const {
    const Json* hq = fields::member(options_.settings, "hq");
    auto site = hq != nullptr && fields::text(*hq, "sitePeerId") == id ? options_.peers->get(id) : std::nullopt;
    return site && site->enabled ? site : std::nullopt;
}

colab::PeerAnswer Colab::ask(const std::string& site, const char* action, const std::string& id, const Json& payload) const {
    try {
        const auto peer = led_site(site);
        if (!peer) return {404, Json{{"error", "colab_site_not_registered"}}};
        const std::string_view what = action;
        const std::string suffix = id.empty() ? "" : "/" + id + (what == colab::kCancel ? "/cancel" : what == colab::kCollect ? "/collect" : "");
        const std::string file = what == colab::kCollect ? fields::text_or_empty(payload, "name") : "";
        auto answer = ask_site(*peer, action, suffix, what == colab::kStatus ? std::nullopt : std::optional(payload), file);
        if (file.empty() || answer.status >= 300) return {answer.status, lapilli::json::parse(answer.body)};
        const auto digest = std::ranges::find(answer.headers, std::string("x-artifact-sha256"), [](const auto& header) { return header.first; });
        const Json value{{"name", file}, {"bytes", answer.body.size()}, {"sha256", digest->second}};
        return {answer.status, value, std::move(answer.body)};
    } catch (const std::exception&) {
        return {502, Json{{"error", "colab_site_response_unverified"}}};
    }
}

LocalResponse Colab::collect(const std::string& id, const LocalRequest& request) {
    const auto job = colab::is_job_id(id) ? runner_.get(id) : std::nullopt;
    if (!job) return no_job();
    const auto wanted = colab::parse_collect(lapilli::json::try_parse(request.body).value_or(Json(nullptr)));
    if (!wanted) return refused(400, "colab_invalid_collect");
    const Json& files = job->state["files"];
    if (files.empty()) return refused(409, "colab_artifacts_unavailable");
    const auto name = fields::text(*wanted, "name");
    if (!name) return json_response(Json{{"files", files}});
    const auto file = std::find_if(files.begin(), files.end(), [&name](const Json& entry) { return entry["name"] == *name; });
    if (file == files.end()) return refused(404, "colab_artifact_missing");
    try {
        return file_response(colab::read_artifact(*job, *file), *file);
    } catch (const std::exception&) {
        return refused(503, "colab_artifact_unavailable");
    }
}

std::optional<LocalResponse> Colab::answer_peer(const federation::Caller& caller, const LocalRequest& request) {
    const colab::MeshRoute route = colab::mesh_route(request.method, request.path);
    if (route.action == nullptr) return std::nullopt;
    // allowsColabPeer: the head office this site names, and for exactly this act.
    if (caller.auth_mode != "cr-v1" || caller.peer_id != fields::text(runner_.site(), "hqPeerId") || !caller.permits(route.action, colab::kResource, options_.now_ms())) {
        return refused(403, "colab_peer_forbidden");
    }
    if (route.id.empty()) {
        const auto wanted = colab::parse_submit(lapilli::json::try_parse(request.body).value_or(Json(nullptr)));
        if (!wanted) return refused(400, "colab_invalid_submit");
        const auto submitted = runner_.submit(*wanted);
        return submitted.job ? json_response(submitted.job->receipt(), submitted.created ? 202 : 200) : refused(submitted.status, submitted.error);
    }
    const std::string action = route.action;
    if (action == colab::kCollect) return collect(route.id, request);
    if (!colab::is_job_id(route.id)) return no_job();
    return shown(action == colab::kCancel ? runner_.cancel(route.id) : runner_.get(route.id));
}

void Colab::add_routes(ApiRouter& router) {
    const auto add = [&router](const char* method, const std::string& path, std::function<LocalResponse(const ApiRequest&)> answer) {
        router.add(method, "/api/v1/colab" + path, [answer = std::move(answer)](const ApiRequest& request) {
            if (!is_loopback_request(request.http)) return refused(403, "colab_loopback_required");
            return request.http.body.size() > colab::kMaxRequestBytes ? refused(413, "colab_request_too_large") : answer(request);
        });
    };
    add("GET", "/site", [this](const ApiRequest&) {
        const auto job = runner_.active();
        Json site = Json::object();
        site["enabled"] = runner_.enabled();
        site["ready"] = runner_.last_ready();
        site["job"] = job ? job->receipt() : Json(nullptr);
        return json_response(site);
    });
    add("POST", "/site/readiness", [this](const ApiRequest&) { return json_response(Json{{"ready", runner_.ready()}}); });
    add("POST", "/site/jobs/:id/cancel", [this](const ApiRequest& request) {
        const std::string id = request.param("id");
        return colab::is_job_id(id) ? shown(runner_.cancel(id)) : no_job();
    });

    /** What the site this one leads is asked; it is the only one these routes know. */
    using Ask = std::function<LocalResponse(const federation::RemotePeer& site, const ApiRequest& request)>;
    const auto ask = [this, add](const char* method, const std::string& path, Ask answer) {
        add(method, "/peers/:site/jobs" + path, [this, answer = std::move(answer)](const ApiRequest& request) {
            const auto site = led_site(request.param("site"));
            if (!site) return refused(404, "colab_site_not_registered");
            if (!request.param("id").empty() && !colab::is_job_id(request.param("id"))) return no_job();
            return answer(*site, request);
        });
    };
    ask("POST", "", [this](const federation::RemotePeer& site, const ApiRequest& request) {
        const auto wanted = colab::parse_submit(request.json_or_null());
        return wanted ? ask_site(site, colab::kSubmit, "", *wanted) : refused(400, "colab_invalid_submit");
    });
    ask("GET", "/:id", [this](const federation::RemotePeer& site, const ApiRequest& request) {
        return ask_site(site, colab::kStatus, "/" + request.param("id"), std::nullopt);
    });
    ask("POST", "/:id/cancel", [this](const federation::RemotePeer& site, const ApiRequest& request) {
        return ask_site(site, colab::kCancel, "/" + request.param("id") + "/cancel", Json::object());
    });
    ask("POST", "/:id/collect", [this](const federation::RemotePeer& site, const ApiRequest& request) {
        const auto wanted = colab::parse_collect(request.json_or_null());
        if (!wanted) return refused(400, "colab_invalid_collect");
        return ask_site(site, colab::kCollect, "/" + request.param("id") + "/collect", *wanted, fields::text_or_empty(*wanted, "name"));
    });
}

} // namespace excubitor::backend
