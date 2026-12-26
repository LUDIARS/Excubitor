// Domain: catalog
// Discovery and reading of the service-owned catalogs (src/catalog/fragments.ts):
// `<root>/<child>/excubitor.catalog.yaml` for each root (ARS_ROOT and EXCUBITOR_FRAGMENT_DIRS),
// skipping links and git worktrees, sorted with localeCompare. Each file is interpolated, parsed
// and shape-checked on its own; a broken file is an issue, not a failure of the whole catalog.
// With a FragmentCache (the long-running supervisor and excubitor-backend.exe) each file keeps its
// last-known-good services across reloads, as the Node version does: a file that cannot be stat'ed,
// read or parsed, and the files under a root that cannot be listed, keep what they last gave
// (issue.retained), with the trust last resolved for them. Without a cache it is a one-shot reader.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <map>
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
    /** Whether services from the last successful read were retained. */
    bool retained = false;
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

/** fileCache and trustCache of fragments.ts. Not thread-safe: one reader at a time. */
struct FragmentCache {
    struct File {
        /** The interpolated content (Node keeps its sha256; equality is the same test). */
        std::string content;
        Json services;
    };
    std::map<std::string, File> files;
    std::map<std::string, bool> trust;
};

struct FragmentContext {
    const env::Reader* env = &env::process_reader();
    /** process.cwd() (resolves relative roots and trust entries). */
    std::string cwd;
    std::string ars_root;
    std::string domain_root;
    /** Last-known-good copies across reads; null for a one-shot read. */
    FragmentCache* cache = nullptr;
};

/** The discovery roots ('/' separators, de-duplicated, in order). */
std::vector<std::string> fragment_roots(const FragmentContext& context);
/** fragmentFiles(): every discovered fragment, trusted or not. */
std::vector<std::string> fragment_files(const FragmentContext& context);
/** readFragmentServicesRaw(): with context.cache, the last-known-good copies are used and updated. */
FragmentAggregate read_fragment_services(const FragmentContext& context);

} // namespace excubitor::catalog
