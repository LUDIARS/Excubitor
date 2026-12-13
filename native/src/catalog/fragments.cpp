#include "catalog/fragments.hpp"

#include "catalog/fragment_trust.hpp"
#include "catalog/roots.hpp"
#include "catalog/yaml_js.hpp"
#include "common/js_object.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <system_error>

namespace excubitor::catalog {

namespace {

namespace stdfs = std::filesystem;

constexpr std::size_t kMaxFragmentBytes = 16u << 20;

struct Source {
    std::string path;
    bool trusted = false;
};

struct Discovery {
    std::vector<Source> sources;
    std::vector<FragmentIssue> issues;
};

/** A TypeError of parseServices (document-shape). */
class ShapeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string normalize_absolute(const FragmentContext& context, const std::string& path) {
    return node_path::forward_slashes(node_path::resolve(context.cwd, path));
}

bool is_git_worktree(const std::string& directory) {
    std::error_code ec;
    return stdfs::is_regular_file(lapilli::fs::from_utf8(node_path::join(directory, ".git")), ec);
}

/** The child directories of a root (links and junctions excluded, as Dirent#isDirectory). */
std::vector<std::string> child_directories(const std::string& root, std::string& error) {
    std::vector<std::string> out;
    std::error_code ec;
    stdfs::directory_iterator it(lapilli::fs::from_utf8(root), ec);
    if (ec) {
        error = ec.message();
        return out;
    }
    for (const stdfs::directory_iterator end; it != end; it.increment(ec)) {
        if (ec) {
            error = ec.message();
            return {};
        }
        std::error_code type_ec;
        if (it->symlink_status(type_ec).type() != stdfs::file_type::directory) continue;
        out.push_back(lapilli::fs::to_utf8(it->path().filename()));
    }
    return out;
}

Discovery discover(const FragmentContext& context, bool resolve_trust) {
    std::map<std::string, Source> sources;
    Discovery discovery;
    for (const std::string& root : fragment_roots(context)) {
        std::string error;
        const std::vector<std::string> children = child_directories(root, error);
        if (!error.empty()) {
            discovery.issues.push_back({"root-read", root, error});
            continue;
        }
        for (const std::string& name : children) {
            const std::string repository = normalize_absolute(context, node_path::join(root, name));
            if (is_git_worktree(repository)) continue;
            const std::string path = normalize_absolute(context, node_path::join(repository, kFragmentFilename));
            std::error_code ec;
            const stdfs::file_status status = stdfs::status(lapilli::fs::from_utf8(path), ec);
            if (ec && status.type() != stdfs::file_type::not_found) {
                discovery.issues.push_back({"file-stat", path, ec.message()});
                continue;
            }
            if (status.type() != stdfs::file_type::regular) continue;
            const bool trusted =
                !resolve_trust || is_trusted_fragment_repository(*context.env, context.cwd, repository, name);
            Source& source = sources[path];
            source.path = path;
            source.trusted = source.trusted || trusted;
        }
    }
    for (auto& [path, source] : sources) discovery.sources.push_back(std::move(source));
    std::stable_sort(discovery.sources.begin(), discovery.sources.end(),
                     [](const Source& a, const Source& b) { return js::locale_compare(a.path, b.path) < 0; });
    return discovery;
}

Json parse_services(std::string_view content) {
    const std::optional<Json> parsed = load_yaml(content);
    if (!parsed || !parsed->is_object()) {
        if (parsed && parsed->is_binary()) throw ShapeError("fragment top-level services must be an array");
        throw ShapeError("fragment top-level must be an object with a services array");
    }
    for (const auto& [key, unused] : parsed->items()) {
        (void)unused;
        if (key != "services") throw ShapeError("service-owned catalog top-level may only contain services");
    }
    const auto services = parsed->find("services");
    if (services == parsed->end() || !services->is_array()) {
        throw ShapeError("fragment top-level services must be an array");
    }
    return *services;
}

} // namespace

std::vector<std::string> fragment_roots(const FragmentContext& context) {
    std::vector<std::string> roots{normalize_absolute(context, context.ars_root)};
    const std::string extra = lapilli::text::js_trim(context.env->get("EXCUBITOR_FRAGMENT_DIRS").value_or(""));
    if (!extra.empty()) {
        for (const std::string& item : lapilli::text::split(extra, ',')) {
            const std::string trimmed = lapilli::text::js_trim(item);
            if (!trimmed.empty()) roots.push_back(normalize_absolute(context, trimmed));
        }
    }
    std::vector<std::string> unique;
    std::set<std::string> seen;
    for (std::string& root : roots) {
        if (seen.insert(root).second) unique.push_back(std::move(root));
    }
    return unique;
}

std::vector<std::string> fragment_files(const FragmentContext& context) {
    std::vector<std::string> out;
    for (const Source& source : discover(context, false).sources) out.push_back(source.path);
    return out;
}

FragmentAggregate read_fragment_services(const FragmentContext& context) {
    Discovery discovery = discover(context, true);
    FragmentAggregate aggregate;
    aggregate.issues = std::move(discovery.issues);
    for (const Source& source : discovery.sources) {
        const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(source.path), kMaxFragmentBytes);
        if (read.status != lapilli::fs::ReadStatus::ok) {
            aggregate.issues.push_back({"file-read", source.path, read.error});
            continue;
        }
        const std::string content =
            interpolate_roots(lapilli::text::sanitize_utf8(read.bytes), context.ars_root, context.domain_root);
        Json services;
        try {
            services = parse_services(content);
        } catch (const ShapeError& error) {
            aggregate.issues.push_back({"document-shape", source.path, error.what()});
            continue;
        } catch (const YamlError& error) {
            aggregate.issues.push_back({"yaml-parse", source.path, error.what()});
            continue;
        }
        if (!services.empty()) aggregate.sources.push_back(source.path);
        for (Json& service : services) aggregate.entries.push_back({std::move(service), source.path, source.trusted});
    }
    return aggregate;
}

} // namespace excubitor::catalog
