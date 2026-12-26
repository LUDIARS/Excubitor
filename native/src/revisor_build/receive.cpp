// Domain: federation
#include "revisor_build/receive.hpp"

#include "common/json_fields.hpp"
#include "common/temp_folder.hpp"
#include "revisor_build/exchange.hpp"
#include "revisor_build/executor.hpp"

#include <utility>

namespace excubitor::revisor_build {

using operations::Record;
using operations::Rejection;

void ReceivedBuild::keep(operations::OperationStore& store) const {
    const auto record = store.get(prepared.operation.id);
    if (record && fields::text(record->meta, "build_directory") == folder->path()) (void)folder->keep();
}

std::variant<Record, ReceivedBuild, Rejection> receive_build(const Json& payload, operations::Requester requester, const ReceiveDeps& deps) {
    const auto place = executor_place(*deps.env, deps.is_mac);
    if (!place) return Rejection{503, "macos_executor_not_configured"};
    const std::string digest = fields::text_or_empty(payload, "digest");
    std::optional<BuildRequest> build;
    try {
        if (operations::is_sha256(digest) && payload.contains("request")) build = parse_build_request(payload["request"]);
    } catch (const BuildError&) {
        // Said below, as for any other body.
    }
    if (!build || build->environment["os"] != "macos") return Rejection{400, "invalid_macos_build_request"};
    if (digest_of(payload["request"]) != digest) return Rejection{400, "request_digest_mismatch"};
    const std::string id = operation_id_of(build->id);
    if (auto known = deps.accept.store->get(id)) {
        const bool same = known->action == operations::kBuildAction && known->requester_peer_id == requester.peer_id && fields::text(known->meta, "build_digest") == digest;
        if (same) return std::move(*known);
        return Rejection{409, "request_identity_conflict"};
    }
    const long long now = deps.accept.now_ms();
    if (build->expires_at <= now) return Rejection{410, "request_expired"};
    if (build->issued_at > now) return Rejection{400, "request_not_yet_valid"};
    try {
        const auto catalog = deps.catalog();
        (void)revisor_root(*catalog);
        (void)select_tests(read_site_config(place->site_config), *build, deps.is_mac, deps.arch);
        std::shared_ptr<TempFolder> folder = stage_build(place->state, *build, payload);
        requester.build = operations::StagedBuild{id, folder->path(), digest};
        auto prepared = operations::prepare(operations::Request{{false, operations::kBuildService}, operations::kBuildAction, {}, {}, {}}.json(), *catalog, requester, deps.accept);
        if (auto* rejection = std::get_if<Rejection>(&prepared)) return Rejection{rejection->status, rejection->error};
        return ReceivedBuild{std::move(std::get<operations::Prepared>(prepared)), std::move(requester), std::move(folder)};
    } catch (const std::exception& error) {
        const std::string code = error.what();
        if (code == "build_environment_mismatch" || code == "build_test_not_registered_on_site") return Rejection{409, code};
        const bool inputs = code.starts_with("invalid_build_input") || code == "invalid_build_file_encoding" || code == "build_input_mismatch" ||
                            code == "build_inputs_too_large" || code == "build_file_too_large" || code == "invalid_build_tests";
        return inputs ? Rejection{400, "invalid_build_inputs"} : Rejection{503, "macos_executor_unavailable"};
    }
}

std::variant<BuildReport, Rejection> report_build(const std::string& operation_id, const std::string& peer_id, operations::OperationStore& store) {
    const auto record = store.get(operation_id);
    if (!record || record->action != operations::kBuildAction || record->requester_peer_id != peer_id) return Rejection{404, "not_found"};
    BuildReport out{record->summary(), std::nullopt};
    // Stopped half way, its result may still be there.
    const bool interrupted = record->status == "failed" && record->error.value_or("").starts_with("interrupted:");
    if (record->status != "succeeded" && !interrupted) return out;
    const auto directory = fields::text(record->meta, "build_directory");
    try {
        if (!directory) throw BuildError("build_result_unavailable");
        (void)read_build_result(*directory);
        out.directory = directory;
    } catch (const std::exception&) {
        if (!interrupted) return Rejection{503, "build_result_unavailable"};
    }
    return out;
}

} // namespace excubitor::revisor_build
