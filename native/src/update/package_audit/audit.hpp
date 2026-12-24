// Domain: update
// The daily look at the packages of all projects and the global CLIs (src/update/package-audit/{auditor,
// local-auditor,global-auditor,config,targets}.ts) and its text (format.ts). A scheduled task runs it
// (`ex-native package-audit --discord --json`).
#pragma once

#include "update/package_audit/release_notes.hpp"
#include "update/package_audit/updates.hpp"

namespace excubitor::package_audit {

/** loadPackageAuditConfig: `package_audit:` of excubitor.config.yaml with its defaults. Throws. */
Json parse_config(const Json& runtime_config);

/** packageTargetsFromCatalog: each folder with a package.json once. */
std::vector<LocalTarget> targets_of(const Json& catalog, const std::string& cwd);

struct AuditOptions {
    Json catalog;
    Json config;
    std::string cwd;
    bool local = true;
    bool global = true;
    bool release_notes = true;
    std::chrono::milliseconds timeout{120000};
    std::size_t concurrency = 4;
    std::string captured_at;
    const env::Reader* env = &env::process_reader();
    process::ExecCapture exec;
    Fetch fetch;
};

/** {capturedAt, summary, updates, vulnerabilities, globalCli, issues} */
Json audit_packages(const AuditOptions& options);

/** The version in what a CLI prints about itself. */
std::optional<std::string> version_in(const std::string& output);

std::string format_text(const Json& report);
std::vector<std::string> format_discord(const Json& report);

} // namespace excubitor::package_audit
