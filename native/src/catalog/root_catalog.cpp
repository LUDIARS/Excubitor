// Domain: catalog
#include "catalog/root_catalog.hpp"

#include "catalog/roots.hpp"
#include "common/node_path.hpp"
#include "secrets/config_store.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/master_key.hpp"

namespace excubitor::catalog {

FragmentContext root_fragment_context(const env::Reader& env, const std::string& root_dir) {
    secrets::MasterKeys keys(env);
    secrets::ConfigStore config(env, keys);
    FragmentContext fragments;
    fragments.env = &env;
    fragments.cwd = root_dir;
    fragments.ars_root = ars_root(env, root_dir);
    fragments.domain_root = secrets::domain_root(env, config);
    return fragments;
}

LoadedCatalog load_root_catalog(const env::Reader& env, const std::string& root_dir, FragmentCache* cache) {
    FragmentContext fragments = root_fragment_context(env, root_dir);
    fragments.cache = cache;
    return load_catalog(fragments, node_path::join(root_dir, "excubitor.config.yaml"));
}

std::vector<std::string> root_catalog_files(const env::Reader& env, const std::string& root_dir) {
    FragmentContext fragments;
    fragments.env = &env;
    fragments.cwd = root_dir;
    fragments.ars_root = ars_root(env, root_dir);
    std::vector<std::string> files{node_path::join(root_dir, "excubitor.config.yaml")};
    for (auto& file : fragment_files(fragments)) files.push_back(std::move(file));
    return files;
}

} // namespace excubitor::catalog
