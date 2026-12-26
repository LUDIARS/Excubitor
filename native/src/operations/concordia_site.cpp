// Domain: federation
#include "operations/concordia_site.hpp"

#include "common/json_fields.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_proof.hpp"

namespace excubitor::operations {
namespace {

constexpr const char* kPath = "/v1/federation/site";

/** The proof that this node may set Concordia up. Throws when Cernere or the administrator's file says no. */
lapilli::http::Headers authorized_headers(const std::string& body, const ConcordiaSiteDeps& deps) {
    const auto config = federation::read_mesh_config(*deps.env);
    if (!config.concordia_audience || !config.concordia_audience->ends_with("/concordia")) throw federation::MeshError("concordia_workload_not_configured");
    const std::string& audience = *config.concordia_audience;
    const std::string token = deps.client->issue_token(config, audience, "hq-config", "service:concordia");
    const federation::SignedRequest signed_request{"PUT", kPath, deps.now_ms(), federation::new_nonce(), body};
    return federation::proof_headers(federation::mesh_private_key(*deps.env, config), config.subject, audience, token, signed_request);
}

} // namespace

Outcome set_concordia_site(const Job& job, const Json* service, const ConcordiaSiteDeps& deps) {
    const auto refuse = [&job](const char* step, const std::string& detail, const std::string& error) {
        job.record({step, false, detail});
        return Outcome::failed(error);
    };
    job.progress->enter("apply");
    const auto token = deps.tokens->take(job.operation.id);
    if (!token || token->empty()) {
        return refuse("validate", "token がありません (受け付け後に Excubitor が再起動した可能性)。依頼し直してください", "token_unavailable");
    }
    const Json* site = fields::member(job.operation.meta, "federation_site");
    const auto url = site == nullptr ? std::nullopt : fields::text(*site, "hq_url");
    const auto id = site == nullptr ? std::nullopt : fields::text(*site, "site_id");
    if (!url || !id) return Outcome::failed("federation_site options missing");
    const auto port = service == nullptr ? std::nullopt : fields::number(*service, "port");
    if (!port) return refuse("validate", "concordia の port が catalog にありません", "concordia_port_unknown");

    lapilli::http::ClientRequest request;
    request.method = "PUT";
    request.url = "http://127.0.0.1:" + std::to_string(static_cast<int>(*port)) + kPath;
    request.body = lapilli::json::stringify(Json{{"hq_url", *url}, {"site_id", *id}, {"token", *token}});
    request.redirect = lapilli::http::RedirectMode::error;
    request.timeout = request.connect_timeout = std::chrono::seconds(15);
    request.user_agent = "excubitor";
    try {
        request.headers = authorized_headers(request.body, deps);
    } catch (const std::exception&) {
        return refuse("authorize", "Concordia workload authorization unavailable", "concordia_workload_authorization_failed");
    }
    request.headers.emplace_back("content-type", "application/json");
    job.record({"validate", true, "site_id=" + *id + " hq_url=" + *url});

    lapilli::http::ClientResponse response;
    try {
        response = deps.fetch(request);
    } catch (const lapilli::http::FetchError&) {
        return refuse("apply", "Concordia connection failed", "concordia_unreachable");
    }
    const std::string status = std::to_string(response.status);
    if (!response.ok()) return refuse("apply", "Concordia が拒否しました (" + status + ")", "concordia_rejected_" + status);
    const Json applied = lapilli::json::try_parse(response.body).value_or(Json(nullptr));
    const bool same = fields::text(applied, "siteId") == id && fields::text(applied, "hqUrl") == url && fields::is_true(applied, "hasToken");
    if (!same) return refuse("apply", "保存後の設定が依頼と一致しません", "concordia_site_mismatch");
    const Json* running = fields::member(applied, "running");
    const bool runs = running != nullptr && *running != Json(false) && *running != Json(0) && *running != Json("");
    job.record({"apply", true, std::string("拠点設定を保存しました (running=") + (runs ? "yes" : "no") + ")"});
    return {};
}

} // namespace excubitor::operations
