// Domain: secrets
#pragma once
#include <functional>
#include <memory>
#include <lapilli/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::vault {
// A single already scoped, normalized document. No VaultDoc, keys or values.
enum class Visibility { secret, shared };
struct EntryMetadata {
    std::string name;
    double updated_at;
    Visibility visibility = Visibility::secret;
};
using NameGroups = std::vector<std::pair<std::string, std::vector<std::string>>>;
struct StatusMetadata {
    std::vector<EntryMetadata> entries;
    NameGroups bindings;
    NameGroups overrides;
    std::vector<std::pair<std::string, double>> cached_services;
};

// Partial Vault.status projection. No authorization or delivery semantics.
// Unsupported or ambiguous metadata produces no result, including no partial list.
std::optional<lapilli::Json> project_metadata(const StatusMetadata& source);
struct ProjectHeader { std::string id, name; };
struct ProjectDocument { std::string id; StatusMetadata metadata; };
// One immutable, authorized whole-inventory generation. A trusted caller must
// withdraw it on revocation and issue a fresh object on every scope/data change.
// No grant for partial access. Confirmed absence is empty, I/O failure nullopt.
struct ProjectSource {
    std::function<std::optional<std::vector<ProjectHeader>>()> list;
    std::function<std::optional<ProjectDocument>(const std::string&)> read;
};
using CurrentProjects = std::function<std::shared_ptr<const ProjectSource>()>;
enum class ProjectState { denied, unavailable, ready };
struct ProjectResult {
    ProjectState state;
    std::optional<lapilli::Json> projects;
};
ProjectResult read_status_projects(const CurrentProjects& current);


// Complete, pre-scoped inventory for one service. A missing document is not
// an empty binding. No values, cache, overrides or service credentials.
struct BindingNames {
    std::vector<std::string> registered;
    std::vector<std::string> bound;
};
struct ProjectBinding {
    std::string id;
    std::optional<BindingNames> document;
};
enum class BindingState { unbound, present, missing, conflict, indeterminate };
BindingState audit_binding(const BindingNames& shared, const std::vector<ProjectBinding>& projects);
}
