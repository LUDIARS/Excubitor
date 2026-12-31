// Domain: http-api
#pragma once

#include "backend/browser_guard.hpp"
#include "vault/status_metadata.hpp"
#include <lapilli/text.hpp>

#include <algorithm>
namespace excubitor::backend {
// Typed public metadata only. No raw documents, filesystem or keystore handle.
// A missing root differs from a present root with no source peer.
struct VaultRootMetadata {
    std::string keystore;
    std::optional<std::string> source_peer_id;
    vault::StatusMetadata metadata;
};
struct VaultStatusSource {
    std::function<std::optional<VaultRootMetadata>()> root;
    vault::ProjectSource projects;
};
// Same contract as CurrentProjects, covering BOTH the root and every project.
// A browser check is not a grant. Never populate this from request parameters.
using CurrentVaultStatus = std::function<std::shared_ptr<const VaultStatusSource>()>;

namespace vault_read_detail {
// Reject paths, control characters and malformed labels even in object keys.
inline bool safe_label(const std::string& s) {
    return !s.empty() && lapilli::text::sanitize_utf8(s)==s && s.find_first_of("/\\:")==std::string::npos &&
           std::none_of(s.begin(),s.end(),[](unsigned char c){return c<32 || c==127;});
}
inline bool safe_fields(const lapilli::Json& value) {
    if (value.is_string()) return safe_label(value.get_ref<const std::string&>());
    if (value.is_structured()) {
        for (auto it=value.begin();it!=value.end();++it) {
            if (value.is_object() && !safe_label(it.key())) return false;
            if (!safe_fields(*it)) return false;
        }
    }
    return true;
}
inline LocalResponse read(const CurrentVaultStatus& current) {
    const auto denied = [] { LocalResponse r; r.status=403; r.body=R"({"error":"forbidden"})"; return r; };
    const auto failed = [] { LocalResponse r; r.status=500; r.body=R"({"error":"internal_server_error"})"; return r; };
    try {
        if (!current) return denied();
        const auto source = current();
        if (!source) return denied();
        const auto root = source->root();
        if (source!=current()) return denied();
        if (!root || (root->keystore!="file" && root->keystore!="dpapi")) return failed();
        const auto fields = vault::project_metadata(root->metadata);
        if (!fields) return failed();
        const auto projects = vault::read_status_projects([&]() -> std::shared_ptr<const vault::ProjectSource> {
            if (current()!=source) return {};
            return {source,&source->projects};
        });
        if (projects.state==vault::ProjectState::denied) return denied();
        if (!projects.projects) return failed();

        using lapilli::Json;
        Json body{{"keystore",root->keystore},
                  {"source_peer_id",root->source_peer_id ? Json(*root->source_peer_id) : Json(nullptr)}};
        for (auto name : {"entries","bindings","overrides","cached_services"})
            body[name]=fields->at(name);
        body["projects"]=*projects.projects;
        if (!safe_fields(body)) return failed();
        LocalResponse result;
        result.body=lapilli::json::stringify(body);
        if (current()!=source) return denied();
        return result;
    } catch (...) {
        return failed();
    }
}
} // namespace vault_read_detail

// Explicit isolated fixture only. No upstream, public policy, CLI or configuration
// switch. The caller cannot change the bind address or install a fallback.
inline std::unique_ptr<RelayServer> isolated_vault_status(CurrentVaultStatus current) {
    RelayOptions options;
    options.host="127.0.0.1";
    options.local=[current=std::move(current)](const LocalRequest& r) -> std::optional<LocalResponse> {
        if (r.path!="/api/v1/vault" || r.method!="GET") return std::nullopt;
        const auto gate=browser_gate(r,false);
        if (auto rejected=browser_rejection(gate)) return rejected;
        if (gate!=BrowserGate::local || r.proxied || r.has_body) {
            LocalResponse rejected;
            rejected.status=403;
            rejected.body=R"({"error":"forbidden"})";
            return rejected;
        }
        return vault_read_detail::read(current);
    };
    return std::make_unique<RelayServer>(std::move(options));
}
} // namespace excubitor::backend
