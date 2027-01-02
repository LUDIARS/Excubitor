// Domain: http-api
#pragma once
#include "backend/native_local.hpp"
#include "backend/release_list.hpp"

namespace excubitor::release_list {
inline constexpr std::string_view detail_prefix="/api/v1/releases/";

// Source is bound by the owner, never selected by a request or by manifest paths.
// An absent source retains the limited layout, not a clean Git status.
struct GitState {
    std::string branch,commit;
    bool dirty;
};
using Metadata=std::function<std::optional<GitState>(std::string_view)>;
inline backend::LocalResponse detail(const backend::LocalRequest& r,const std::string& root,
                                      const Metadata& source={}) {
    namespace be=backend;
    if (r.method!="GET" || !r.verified_loopback || r.proxied || r.ambiguous || r.has_body ||
        be::browser_gate(r,false)!=be::BrowserGate::local)
        return be::local_error(403,"forbidden");
    if (r.target!=r.path || !r.path.starts_with(detail_prefix)) return be::local_error(404,"not_found");
    const auto name=std::string_view(r.path).substr(detail_prefix.size());
    if (!release_identifier(name)) return be::local_error(404,"not_found");
    try {
        auto result=layout(read(root),name);
        if (result.is_null()) return be::local_error(404,"not_found");
        if (source) {
            auto& plan=result.at("plan");
            for (auto& row:plan.at("components")) {
                auto git=source(row.at("code").get<std::string>());
                if (!git || !release_identifier(git->branch) || git->commit.size()<4 ||
                    git->commit.size()>64 || git->commit.find_first_not_of("0123456789abcdef")!=std::string::npos)
                    return be::local_error(503,"metadata_unavailable");
                row["git"]={{"branch",git->branch},{"commit",git->commit},{"dirty",git->dirty}};
            }
            // Git metadata alone cannot attest to the configured repository paths.
            plan["errors"]=Json::array({"repository_paths_unverified"});
        }
        return {200,"application/json",lapilli::json::stringify(result)};
    } catch (...) { return be::local_error(503,"manifest_unavailable"); }
}
} // namespace excubitor::release_list
