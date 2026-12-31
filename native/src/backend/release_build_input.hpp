// Domain: http-api
#pragma once
#include "backend/offline_reads.hpp"

namespace excubitor::offline {
// Parsed JSON only. No path, runner, permission or output directory is inferred.
inline std::optional<Json> release_build_input(const Json& body) {
    if (!body.is_object()) return std::nullopt;
    auto options=Json::object();
    if (auto it=body.find("version"); it!=body.end()) {
        if (!it->is_string() || !release_identifier(it->get_ref<const std::string&>()))
            return std::nullopt;
        options["version"]=*it;
    }
    for (auto key : {"skipBuild","skipInstall","skipArchive"}) {
        if (auto it=body.find(key); it!=body.end()) {
            if (!it->is_boolean()) return std::nullopt;
            options[key]=*it;
        }
    }
    return options;
}
}
