// Domain: local-postgres
// Postgres as a Windows service under its own account (src/local-postgres/windows-service.ts, provision-plan.ts, provision.ts):
// `NT SERVICE\ludiars-pg-local`, which is no administrator and has no password to look after. The user Excubitor runs as may ask
// after it, start and stop it.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace excubitor::local_postgres {

inline constexpr const char* kServiceName = "ludiars-pg-local";

/** "running", "stopped", ... from what `sc query` prints; empty when there is none. The numbers are the same in every language. */
std::string parse_service_state(const std::string& output);
/** The service's access list (`sc sdshow`) with a line that lets `sid` query, start and stop it. Throws. */
std::string grant_service_control(const std::string& sddl, const std::string& sid);

/** "missing" without such a service, "unknown" for a state that is not understood. Throws. */
std::string query_service();
void start_service();
/** A clean end of the server. */
void stop_service();

struct ProvisionStep {
    std::string label;
    /** A System32 tool, a whole path, or "sdset". */
    std::string command;
    std::vector<std::string> args;
};
struct ProvisionInput {
    std::string pg_ctl;
    std::string install_root;
    std::string data_dir;
    /** Who runs Excubitor. */
    std::string worker_sid;
    bool service_exists = false;
};
/** What an administrator does once, after initialize, to give the cluster to its own account. Throws when worker_sid is no SID. */
std::vector<ProvisionStep> provision_plan(const ProvisionInput& input);
/** Runs the steps; throws unless this shell is an administrator's. */
void provision(const std::vector<ProvisionStep>& steps, const std::function<void(const std::string& line)>& say);

} // namespace excubitor::local_postgres
