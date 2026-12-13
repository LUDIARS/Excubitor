// Discovery and reading of the service-owned catalogs (src/catalog/fragments.ts):
// `<root>/<child>/excubitor.catalog.yaml` for each root (ARS_ROOT and EXCUBITOR_FRAGMENT_DIRS),
// skipping links and git worktrees, sorted with localeCompare. Each file is interpolated, parsed
// and shape-checked on its own; a broken file is an issue, not a failure of the whole catalog.
// The Node version also keeps a last-known-good copy per file across reloads; that cache belongs
// to the long-running supervisor (stage 3) and is not part of this one-shot reader.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::catalog {

using Json = lapilli::Json;

inline constexpr const char* kFragmentFilename = "excubitor.catalog.yaml";

struct FragmentIssue {
    /** root-read / file-stat / file-read / yaml-parse / document-shape */
    std::string kind;
    std::string source;
    std::string message;
};

struct FragmentEntry {
    Json service;
    std::string source;
    bool trusted = false;
};

struct FragmentAggregate {
    std::vector<FragmentEntry> entries;
    /** Files that contributed at least one service. */
    std::vector<std::string> sources;
    std::vector<FragmentIssue> issues;
};

struct FragmentContext {
    const env::Reader* env = &env::process_reader();
    /** process.cwd() (resolves relative roots and trust entries). */
    std::string cwd;
    std::string ars_root;
    std::string domain_root;
};

/** The discovery roots ('/' separators, de-duplicated, in order). */
std::vector<std::string> fragment_roots(const FragmentContext& context);
/** fragmentFiles(): every discovered fragment, trusted or not. */
std::vector<std::string> fragment_files(const FragmentContext& context);
/** readFragmentServicesRaw() without the cross-reload cache. */
FragmentAggregate read_fragment_services(const FragmentContext& context);

} // namespace excubitor::catalog
