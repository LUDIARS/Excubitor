// Domain: catalog
#include "common/local_redis.hpp"
#include "catalog/loader.hpp"
#include "common/service_port.hpp"

#include "catalog/catalog_schema.hpp"
#include "catalog/roots.hpp"
#include "catalog/yaml_js.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <map>
#include <set>

namespace excubitor::catalog {

namespace {

constexpr std::size_t kMaxRuntimeConfigBytes = 16u << 20;

std::string code_of(const Json& service) {
    if (service.is_object()) {
        const auto code = service.find("code");
        if (code != service.end() && code->is_string()) return code->get<std::string>();
    }
    return "?";
}

} // namespace

Json read_runtime_config(const FragmentContext& context, const std::string& path) {
    const std::string absolute = node_path::resolve(context.cwd, path);
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(absolute), kMaxRuntimeConfigBytes);
    if (read.status != lapilli::fs::ReadStatus::ok) throw CatalogError("cannot read " + absolute + ": " + read.error);
    std::optional<Json> parsed =
        load_yaml(interpolate_roots(lapilli::text::sanitize_utf8(read.bytes), context.ars_root, context.domain_root));
    if (!parsed || parsed->is_null()) return Json::object();
    if (!parsed->is_object()) throw CatalogError("Excubitor runtime config must be a YAML object");
    if (parsed->contains("services")) {
        throw CatalogError(
            "Excubitor runtime config must not contain services; each service owns excubitor.catalog.yaml");
    }
    return *parsed;
}

LoadedCatalog load_catalog(const FragmentContext& context, const std::string& runtime_config_path) {
    LoadedCatalog loaded;
    Json config = read_runtime_config(context, runtime_config_path);

    std::vector<std::string> order;
    std::map<std::string, std::pair<Json, std::string>> by_code;
    std::set<std::string> conflicted;
    const FragmentAggregate aggregate = read_fragment_services(context);
    for (const FragmentIssue& issue : aggregate.issues) {
        loaded.warnings.push_back("catalog fragment load issue: " + issue.kind + " " + issue.source + ": " + issue.message +
                                  (issue.retained ? " (last good kept)" : ""));
    }
    const auto configured=context.env->get("EXCUBITOR_PORT");
    bool owner_seen=false;
    for (const FragmentEntry& fragment : aggregate.entries) {
        if (configured && fragment.trusted && code_of(fragment.service)=="excubitor") {
            const auto declared=fragment.service.find("port");
            if (owner_seen || declared==fragment.service.end() || !declared->is_number() ||
                declared->get<double>()!=required_service_port(configured))
                throw CatalogError("excubitor catalog port missing, duplicate or inconsistent with EXCUBITOR_PORT");
            owner_seen=true;
        }
        zod::Context issues;
        std::optional<Json> service = zod::safe_parse(service_schema(), fragment.service, issues);
        if (!service) {
            loaded.warnings.push_back("invalid catalog fragment service ignored: " + fragment.source + " "
                                      + code_of(fragment.service) + " (" + issues.first_issue().value_or("") + ")");
            continue;
        }
        const std::string code = (*service)["code"].get<std::string>();
        if (!fragment.trusted) {
            loaded.warnings.push_back("untrusted catalog fragment service ignored: " + fragment.source + " " + code);
            continue;
        }
        if (code==local_redis::code && (!local_redis::declaration(fragment.service) ||
            service->at("cwd")!=node_path::join(node_path::dirname(fragment.source),"state") ||
            service->at("exec")!=node_path::join(node_path::dirname(fragment.source),"bin/redis-server"))) {
            loaded.warnings.push_back("invalid local Redis declaration ignored");
            by_code.erase(code);
            conflicted.insert(code);
            continue;
        }
        if (const auto previous = by_code.find(code); previous != by_code.end()) {
            loaded.warnings.push_back("conflicting service-owned catalogs ignored: " + code + " ("
                                      + previous->second.second + ", " + fragment.source + ")");
            by_code.erase(previous);
            conflicted.insert(code);
            continue;
        }
        if (conflicted.count(code) > 0) {
            loaded.warnings.push_back("additional conflicting service-owned catalog ignored: " + code + " " + fragment.source);
            continue;
        }
        order.push_back(code);
        by_code.emplace(code, std::make_pair(std::move(*service), fragment.source));
    }

    Json services = Json::array();
    for (const std::string& code : order) {
        const auto found = by_code.find(code);
        if (found != by_code.end()) services.push_back(found->second.first);
    }
    if (services.empty()) loaded.warnings.push_back("no trusted service-owned catalogs discovered");

    config["services"] = std::move(services);
    zod::Context issues;
    std::optional<Json> catalog = zod::safe_parse(catalog_schema(), config, issues);
    if (!catalog) throw CatalogError("invalid Excubitor catalog: " + issues.first_issue().value_or("?"));
    loaded.catalog = std::move(*catalog);
    return loaded;
}

} // namespace excubitor::catalog
