// Domain: federation
#include "operations/site_client.hpp"

#include "chain/own_contract.hpp"
#include "common/file_digest.hpp"
#include "common/json_fields.hpp"
#include "common/temp_folder.hpp"
#include "federation/mesh_policy.hpp"
#include "operations/request.hpp"
#include "operations/site_sources.hpp"
#include "revisor_build/build_request.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <algorithm>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <stdexcept>

namespace excubitor::operations {
namespace {

using federation::PeerCallResult;
using federation::PeerLink;

constexpr std::chrono::seconds kPieceWait{30};
/** A piece that was lost on the way is asked for again. */
constexpr int kPieceTries = 3;
/** What the build's site may take to fetch the files and say it has them. */
constexpr std::chrono::minutes kReceiptWait{1};
constexpr std::int64_t kRetainMs = 3'600'000;

/** Why nothing came, in the other side's word where it said one. */
std::string reason_of(const celeritas::Answer& answer) {
    if (!answer.refused) return answer.reason.empty() ? "no answer" : answer.reason;
    const std::string reason = chain::reason_of(*answer.refused);
    return reason.empty() ? answer.refused->message : reason;
}

/** As the peer's answer over HTTPS would have been. */
PeerCallResult result_of(const celeritas::Answer& answer) {
    PeerCallResult out;
    if (answer.body) return out;
    out.error = reason_of(answer);
    // 503: nobody can say; anything else is a verdict.
    if (answer.refused) out.status = answer.refused->code == static_cast<std::uint16_t>(chain::OwnError::unavailable) ? 503 : 409;
    return out;
}

Json as_json(const portus::Json& value) { return lapilli::json::parse(value.dump()); }

} // namespace

std::optional<SiteClient::Site> SiteClient::site_of(const std::string& peer_id) const {
    auto policy = federation::read_mesh_policy(*deps_.env);
    const auto* peer = policy.config ? policy.config->peer(peer_id) : nullptr;
    if (peer == nullptr || !peer->link) return std::nullopt;
    Site site{{}, peer->subject, *peer->link};
    site.config = std::move(*policy.config);
    return site;
}

std::optional<PeerLink> SiteClient::link_of(const std::string& peer_id) const {
    const auto site = site_of(peer_id);
    return site ? std::optional(site->link) : std::nullopt;
}

std::string SiteClient::grant(const Site& site, const std::string& action, const std::string& resource) const {
    return deps_.client->issue_token(site.config, site.subject, action, resource);
}

portus::Json SiteClient::follow(const PeerLink& link, celeritas::ChainRequest request) const {
    const auto client = deps_.chains_at(link);
    if (!client) throw std::runtime_error("the connection between services is not set up here");
    struct Ended {
        std::mutex mutex;
        std::condition_variable changed;
        bool over = false;
        std::optional<portus::Json> data;
        std::string reason;
    };
    const auto ended = std::make_shared<Ended>();
    request.credentials = [credential = deps_.credential, service = link.service](std::uint16_t) { return celeritas::ChainCredentials{.service_auth = credential(service)}; };
    celeritas::ChainEvents events;
    events.ended = [ended](const portus::ChainCall& call, celeritas::ChainEnd end, const std::optional<celeritas::Refused>& refused) {
        std::lock_guard lock(ended->mutex);
        ended->over = true;
        if (end == celeritas::ChainEnd::Finished && call.state() == portus::ChainState::succeeded) {
            ended->data = call.data().value_or(portus::Json::object());
        } else {
            ended->reason = refused ? chain::reason_of(*refused) : std::string(celeritas::to_string(end));
            // The unit that failed says more than the root, which only says that one did.
            for (const auto& [id, unit] : call.units()) {
                if (unit.status == portus::UnitStatus::failed && unit.error && unit.error->kind != "child-failed") ended->reason = unit.error->kind;
            }
        }
        ended->changed.notify_all();
    };
    const auto id = client->start(std::move(request), std::move(events));
    std::unique_lock lock(ended->mutex);
    while (!ended->over) {
        ended->changed.wait_for(lock, std::chrono::milliseconds(200));
        if (ended->over || deps_.running()) continue;
        lock.unlock();
        client->forget(id);
        throw std::runtime_error("Excubitor stops");
    }
    if (!ended->data) throw std::runtime_error(ended->reason);
    return *ended->data;
}

void SiteClient::fetch(const PeerLink& link, const chain::FileNote& note, const std::string& grant, const std::string& destination) const {
    std::ofstream file(lapilli::fs::from_utf8(destination), std::ios::binary | std::ios::trunc);
    std::uint64_t offset = 0;
    for (bool last = false; !last;) {
        if (!deps_.running()) throw std::runtime_error("Excubitor stops");
        auto params = portus::Json::object({{"ref", note.ref}, {"offset", static_cast<double>(offset)}});
        if (offset == 0 && !grant.empty()) params.set("grant", grant);
        celeritas::Answer answer;
        for (int tries = 0; tries < kPieceTries && !answer.body && !answer.refused; ++tries) answer = deps_.call(link, chain::kSiteFileRead, params, kPieceWait);
        if (!answer.body) throw std::runtime_error(reason_of(answer));
        const auto* data = answer.body->find("data");
        const auto* end = answer.body->find("last");
        const auto piece = data != nullptr && data->is_string() ? lapilli::crypto::base64_decode(data->as_string()) : std::nullopt;
        if (!piece || end == nullptr || offset + piece->size() > note.bytes || (piece->empty() && note.bytes > 0)) throw std::runtime_error("the file came in another shape");
        file.write(piece->data(), static_cast<std::streamsize>(piece->size()));
        offset += piece->size();
        last = end->as_bool();
    }
    file.close();
    if (!file) throw std::runtime_error("cannot write the file");
    if (offset != note.bytes || file_sha256(destination) != note.sha256) throw std::runtime_error("the file is not the one that was announced");
}

std::optional<federation::MeshClient::Download> SiteClient::bundle(const federation::RemotePeer& peer, const std::string& repository, const std::string& destination) const {
    federation::MeshClient::Download out;
    try {
        const auto site = site_of(peer.id);
        if (!site) return std::nullopt;
        celeritas::ChainRequest request;
        request.operation = chain::kSiteBundleCreate;
        request.contract_version = chain::kOwnContractVersion;
        request.params = portus::Json::object({{"grant", grant(*site, "bundle", "repository:" + repository)}, {"repo", repository}});
        request.context.chain = lapilli::crypto::random_hex(16);
        request.timing.timeout_ms = kBundleTimeoutMs;
        request.retain_ms = kRetainMs;
        const auto made = follow(site->link, std::move(request));
        const auto* current = made.find("upToDate");
        if (current != nullptr && current->as_bool()) {
            out.up_to_date = true;
        } else {
            const auto note = chain::FileNote::read(made);
            if (!note) throw std::runtime_error("the bundle was announced in another shape");
            // It may have taken longer to make than a permission lives.
            fetch(site->link, *note, grant(*site, "bundle", "repository:" + repository), destination);
        }
        out.ok = true;
    } catch (const std::exception& error) {
        out.error = error.what();
    }
    return out;
}

std::optional<PeerCallResult> SiteClient::request_build(const federation::RemotePeer& peer, const std::string& operation_id, const std::string& body) const {
    PeerCallResult out;
    try {
        const auto site = site_of(peer.id);
        if (!site) return std::nullopt;
        const Scope scope = scope_of({false, kBuildService}, kBuildAction);
        const auto permission = grant(*site, scope.action, scope.resource);
        const auto folder = std::make_shared<TempFolder>("excubitor-build-send-");
        const std::string path = folder->file("payload.json");
        lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(path), body);
        const auto note = deps_.files->hold(site->link.service, path, folder);
        // The same request again is the same chain.
        const auto context = portus::Json::object({{"chain", lapilli::crypto::sha256_hex(operation_id).substr(0, 32)}, {"call", "1"}, {"unitLimit", static_cast<double>(portus::kChainMaxUnits)}, {"waitMs", 1.0}});
        const auto answer = deps_.call(site->link, chain::kSiteBuildRequest, portus::Json::object({{"ctx", context}, {"grant", permission}, {"payload", note.json()}}), kReceiptWait);
        deps_.files->drop(note.ref);
        out = result_of(answer);
        // It has the very same request from before.
        if (answer.body || out.error == "build_known_already") {
            out = {};
            out.ok = true;
            out.status = 202;
            out.data = Json{{"operation", Json{{"id", operation_id}, {"action", kBuildAction}, {"status", "queued"}, {"error", nullptr}}}};
        }
    } catch (const std::exception& error) {
        out.error = error.what();
    }
    return out;
}

std::optional<PeerCallResult> SiteClient::read_build(const federation::RemotePeer& peer, const std::string& operation_id) const {
    PeerCallResult out;
    try {
        const auto site = site_of(peer.id);
        if (!site) return std::nullopt;
        const auto answer = deps_.call(site->link, chain::kSiteBuildRead, portus::Json::object({{"grant", grant(*site, "monitor", "node:" + site->subject)}, {"id", operation_id}}), kReceiptWait);
        out = result_of(answer);
        if (!answer.body) return out;
        Json told = as_json(*answer.body);
        out.data = Json{{"operation", told["operation"]}};
        if (const auto* log = answer.body->find("log")) {
            const auto note = chain::FileNote::read(*log);
            if (!note || note->bytes > revisor_build::kMaxLogBytes) throw std::runtime_error("the log was announced in another shape");
            const TempFolder folder("excubitor-build-log-");
            const std::string path = folder.file("build.log");
            fetch(site->link, *note, "", path);
            out.data["artifact"] = Json{{"result", told["result"]}, {"log", lapilli::crypto::base64_encode(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), revisor_build::kMaxLogBytes))}};
        }
        out.ok = true;
        out.status = 200;
    } catch (const std::exception& error) {
        out = {};
        out.error = error.what();
    }
    return out;
}

} // namespace excubitor::operations
