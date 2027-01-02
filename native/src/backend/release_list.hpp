// Domain: http-api
#pragma once
#include "catalog/yaml_js.hpp"
#include "backend/job_journal_read.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <filesystem>

namespace excubitor::release_list {
using lapilli::Json;
using journal::primitive;
inline bool release_identifier(std::string_view s) {
    constexpr std::string_view first = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    return !s.empty() && s.size()<=64 && first.find(s.front())!=std::string_view::npos &&
           s.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._+-")==std::string_view::npos;
}
inline Json releases(const Json& input) {
    if (!input.is_array()) throw std::invalid_argument("array");
    Json output = Json::array();
    for (const auto& m : input) {
        auto name = m.at("name").get<std::string>();
        auto primary = m.at("primary").get<std::string>();
        if (!release_identifier(name) || !m.at("components").is_array()) throw std::invalid_argument("manifest");
        Json components = Json::array();
        int count = 0;
        for (const auto& component : m.at("components")) {
            auto code = component.at("code").get<std::string>();
            auto role = component.at("role").get<std::string>();
            if (role == "primary") {
                if (code != primary) throw std::invalid_argument("primary");
                ++count;
            } else if (role == "cli") {
                if (component.at("bin_name").get<std::string>().empty() ||
                    component.at("bin_entry").get<std::string>().empty())
                    throw std::invalid_argument("missing CLI metadata");
            } else if (role != "optional" && role != "lib") throw std::invalid_argument("unsupported role");
            components.push_back(Json{{"code",code},{"role",role}});
        }
        if (count != 1) throw std::invalid_argument("primary count");
        output.push_back(Json{{"name",name},{"display_name",primitive(m,"display_name",name)},
                              {"description",primitive(m,"description")},{"primary",primary},
                              {"components",components},{"error",nullptr}});
    }
    return Json{{"releases",output}};
}

// Only the manifest from the pinned source tree is approved. A second file
// invalidates the whole view, so that a partial result cannot look complete.
inline Json read(const std::string& root) {
    namespace fs=std::filesystem;
    const auto dir=lapilli::fs::from_utf8(root)/"releases";
    const auto status=fs::symlink_status(dir);
    if (!fs::exists(status)) return releases(Json::array());
    if (!fs::is_directory(status)) throw std::invalid_argument("release directory");
    auto items=Json::array();
    for (const auto& entry:fs::directory_iterator(dir)) {
        const auto& path=entry.path();
        if (path.extension()!=".yaml" && path.extension()!=".yml") continue;
        if (path.filename()!="discutere-allinone.yaml" || !fs::is_regular_file(entry.symlink_status()))
            throw std::invalid_argument("unapproved manifest");
        const auto bytes=lapilli::fs::read_file_or_throw(path,65536);
        if (lapilli::crypto::sha256_hex(bytes)!="c6e1edb69f406946dc398074151c0acc02c92682f65984c57c7d6b520f4f6a29")
            throw std::invalid_argument("manifest changed");
        items.push_back(catalog::load_yaml(bytes).value());
    }
    return releases(items);
}
// Use only the already public fields from a single validated list snapshot.
// Plan order matches release/plan.ts. Never inspect component paths or run Git.
inline Json layout(const Json& snapshot,std::string_view name) {
    for (const auto& row:snapshot.at("releases")) {
        if (row.at("name")!=Json(std::string(name))) continue;
        Json components=Json::array(),order=Json::array();
        for (const auto& item:row.at("components")) {
            auto code=item.at("code").get<std::string>();
            if (!release_identifier(code)) throw std::invalid_argument("component");
            const bool primary=item.at("role")=="primary";
            components.push_back(Json{{"code",code},{"role",item.at("role")},
                {"bundleSubdir",primary?"app":"packages/"+code}});
            if (!primary) order.push_back(code);
        }
        order.push_back(row.at("primary"));
        auto manifest=row;
        manifest.erase("error");
        return Json{{"manifest",manifest},{"plan",{
            {"components",components},{"buildOrder",order},{"layoutOnly",true},
            {"errors",Json::array({"repository_metadata_unverified"})}}}};
    }
    return nullptr;
}
} // namespace excubitor::release_list
