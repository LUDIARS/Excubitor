// Domain: federation
#include "operations/accept.hpp"

#include "backend/catalog_state.hpp"
#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"
#include "federation/health_payload.hpp"
#include "operations/mesh_source.hpp"
#include "operations/reauthorize.hpp"
#include "process/git_head.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <charconv>

namespace excubitor::operations {
namespace {

/** The Colab runner is no service of the catalog, and nobody operates it from outside. */
constexpr const char* kColabService = "colab-site-runner";
constexpr std::chrono::seconds kGitTimeout{15};

Rejection conflict(const std::string& error, Json detail = nullptr) { return {409, error, std::move(detail)}; }

bool takes_updates(const Request& request) { return request.action == "update" || request.action == "deploy"; }

/** `git rev-list --count <ref>..HEAD`; unset when there is no such ref, which is no reason to refuse. */
std::optional<long long> commits_ahead(const std::string& dir, const std::string& ref, const process::ExecCapture& exec) {
    const auto counted = exec("git", {"rev-list", "--count", ref + "..HEAD"}, dir, kGitTimeout, false);
    const std::string text = lapilli::text::js_trim(counted.stdout_text);
    long long count = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), count);
    return counted.ok && parsed.ec == std::errc{} ? std::optional(count) : std::nullopt;
}

struct Place {
    std::string dir;
    std::string branch;
    std::optional<std::string> repository;
};

std::variant<Place, Rejection> service_place(const Json& service, const std::string& code, const PreflightDeps& deps) {
    const auto check = deps.steps->check_ready(service);
    if (check.ready) return Place{check.ready->repo_dir, check.ready->branch, fields::text(service, "repo")};
    if (check.failure.step == "repo") return conflict("repo_not_found", code + " に git checkout がありません");
    if (check.failure.step == "dirty_check") return conflict("dirty_worktree", code + " に未コミット変更があります");
    return conflict("detached_head", code + " のブランチを特定できません");
}

std::variant<Place, Rejection> own_place(const Json& catalog, const PreflightDeps& deps) {
    const SelfCheckout self = self_checkout(catalog, deps.root);
    const auto status = deps.exec("git", update::dirty_status_args(), self.dir, std::chrono::seconds(5), false);
    if (!status.ok) return conflict("git_status_unavailable", "Excubitor の git の状態を確認できません");
    if (!lapilli::text::js_trim(status.stdout_text).empty()) return conflict("dirty_worktree", "Excubitor に未コミット変更があります");
    const auto head = process::read_head(process::locate_git_checkout(self.dir), self.dir);
    if (!head.branch || head.branch->empty() || head.branch == "HEAD") return conflict("detached_head", "Excubitor のブランチを特定できません");
    return Place{self.dir, *head.branch, self.repository};
}

Json meta_of(const Request& request, const Requester& requester) {
    Json meta = Json::object();
    if (request.bootstrap) meta["bootstrap"] = *request.bootstrap;
    if (request.data) meta["data"] = *request.data;
    // Never the token.
    if (request.federation_site) {
        meta["federation_site"] = Json{{"hq_url", (*request.federation_site)["hq_url"]}, {"site_id", (*request.federation_site)["site_id"]}};
    }
    if (requester.build) {
        meta["build_directory"] = requester.build->directory;
        meta["build_digest"] = requester.build->digest;
    }
    if (requester.request_digest) meta[kRequestDigestMeta] = *requester.request_digest;
    if (requester.approval) meta[kSiteApprovalMeta] = *requester.approval;
    return meta;
}

} // namespace

bool may_try_later(const Rejection& rejection) {
    return rejection.error == "operation_busy" || rejection.error == "daily_update_active" || rejection.error == "git_status_unavailable";
}

std::optional<std::string> update_source(const env::Reader& env) {
    const std::string text = lapilli::text::js_trim(env.get("EXCUBITOR_UPDATE_SOURCE").value_or(""));
    if (text.empty()) return "origin";
    return text == "origin" || text == "mesh" ? std::optional(text) : std::nullopt;
}

SelfCheckout self_checkout(const Json& catalog, const std::string& root) {
    const Json* own = backend::find_service(catalog, kSelfService);
    if (own == nullptr) return {root, std::nullopt};
    return {fields::text(*own, "cwd").value_or(root), fields::text(*own, "repo")};
}

std::variant<Request, Rejection> check_request(Request request, const Json& catalog, const std::map<std::string, bool>& coverage,
                                               const std::optional<std::string>& source) {
    static const std::vector<std::string> kOwnActions{"update", "restart", "deploy", "reflect", "stash"};
    const auto among = [&request](const std::vector<std::string>& actions) { return std::find(actions.begin(), actions.end(), request.action) != actions.end(); };
    if (request.target.self && !among(kOwnActions)) return Rejection{400, "action_not_allowed_for_target"};
    if (!request.target.self) {
        const std::string& code = request.target.code;
        const Json* service = code == kColabService ? nullptr : backend::find_service(catalog, code);
        const bool may_bootstrap = request.action == "bootstrap" || (takes_updates(request) && request.bootstrap);
        const bool missing = service == nullptr ? code == kColabService || !may_bootstrap
                                                : fields::is_true(*service, "disabled") && request.action != "bootstrap";
        if (missing) return Rejection{404, "service_not_found"};
        if (service == nullptr) request.action = "bootstrap";
        if (const auto covered = coverage.find(code); covered != coverage.end() && !covered->second) return conflict("service_not_covered_by_this_node");
        if ((code == kSelfService || code == "excubitor-viewer-dmz") && among({"update", "deploy", "reflect", "stash"})) {
            return conflict("use_excubitor_service_target", Json{{"target", Json{{"kind", "excubitor"}}}, {"action", request.action}});
        }
    }
    if (!source) return Rejection{500, "invalid_update_source_config"};
    return request;
}

std::optional<Rejection> preflight(const Request& request, const std::string& source, const Json& catalog, bool from_peer, const PreflightDeps& deps) {
    const bool mesh = source == "mesh";
    if (request.action == "bootstrap" && mesh && !from_peer) {
        return conflict("mesh_source_unavailable", "取得元が mesh の bootstrap は依頼元の拠点から clone します (他拠点からの依頼でだけ使えます)");
    }
    if (!takes_updates(request)) return std::nullopt;
    const Json* service = request.target.self ? nullptr : backend::find_service(catalog, request.target.code);
    if (!request.target.self && service == nullptr) return std::nullopt;
    const auto found = request.target.self ? own_place(catalog, deps) : service_place(*service, request.target.code, deps);
    if (const auto* refused = std::get_if<Rejection>(&found)) return *refused;
    const Place& place = std::get<Place>(found);
    if (mesh && !from_peer) return conflict("mesh_source_unavailable", "取得元が mesh ですが依頼元の拠点がありません (他拠点からの依頼でだけ使えます)");
    if (mesh && !place.repository) return conflict("mesh_source_unavailable", "catalog に repo が無いため依頼元の checkout を特定できません");
    const auto ahead = commits_ahead(place.dir, mesh ? kMeshRemoteRef : "origin/" + place.branch, deps.exec);
    if (ahead && *ahead > 0) {
        return conflict("not_fast_forward", "手元に取り込み元より先行したコミットが " + std::to_string(*ahead) + " 件あります (fast-forward できません)");
    }
    return std::nullopt;
}

std::variant<Prepared, Rejection> prepare(const Json& body, const Json& catalog, const Requester& requester, const AcceptDeps& deps) {
    auto parsed = parse_request(body);
    if (auto* issues = std::get_if<Json>(&parsed)) return Rejection{400, "invalid_body", std::move(*issues)};
    const auto source = update_source(*deps.env);
    const auto coverage = deps.database->with([](db::Database& db) { return federation::read_coverage_prefs(db); });
    auto checked = check_request(std::move(std::get<Request>(parsed)), catalog, coverage, source);
    if (auto* refused = std::get_if<Rejection>(&checked)) return std::move(*refused);
    const Request& request = std::get<Request>(checked);
    if (request.action == kBuildAction && !requester.build) return Rejection{400, "use_revisor_build_exchange"};
    if (auto refused = preflight(request, *source, catalog, requester.peer_id.has_value(), deps.preflight)) return std::move(*refused);

    Prepared out;
    NewOperation& given = out.operation;
    given.id = requester.build ? requester.build->id : deps.new_id();
    given.requested_by = requester.requested_by;
    given.requester_peer_id = requester.peer_id;
    given.target = request.target;
    given.action = request.action;
    given.source = *source;
    given.meta = meta_of(request, requester);
    given.now_ms = deps.now_ms();
    if (request.federation_site) out.site_token = (*request.federation_site)["token"].get<std::string>();
    return out;
}

Record enqueue(const Prepared& prepared, const Requester& requester, const AcceptDeps& deps) {
    const NewOperation& given = prepared.operation;
    // What only memory holds is there before the queue can take the row.
    if (requester.authorize) deps.permits->hold(given.id, requester.expires_at, requester.authorize, given.now_ms);
    if (prepared.site_token) deps.site_tokens->hold(given.id, *prepared.site_token);
    const Record record = deps.store->create(given);
    if (deps.database->with([](db::Database& db) { return daily::DailyStore(db).active_run().has_value(); })) {
        deps.store->append_step(record.id, {"queued", true, "日次更新の実行中のため、完了してから実行します"});
    }
    deps.runner->wake();
    return record;
}

std::variant<Record, Rejection> accept(const Json& body, const Json& catalog, const Requester& requester, const AcceptDeps& deps) {
    auto prepared = prepare(body, catalog, requester, deps);
    if (auto* refused = std::get_if<Rejection>(&prepared)) return std::move(*refused);
    if (requester.build) {
        // Two of the same may arrive at once.
        if (auto known = deps.store->get(requester.build->id)) {
            const bool same = known->action == kBuildAction && known->requester_peer_id == requester.peer_id &&
                              fields::text(known->meta, "build_digest") == requester.build->digest;
            if (same) return std::move(*known);
            return conflict("request_identity_conflict");
        }
    }
    return enqueue(std::get<Prepared>(prepared), requester, deps);
}

} // namespace excubitor::operations
