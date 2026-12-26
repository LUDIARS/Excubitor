// Domain: local-postgres
// The settings of the Postgres clusters on this PC (src/local-postgres/cluster-config.ts, cluster.ts, src/pg-test/config.ts): TCP
// from this machine only, SCRAM only, no statement, parameter or value in the server's log, the log kept for seven days.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace excubitor::local_postgres {

using Settings = std::vector<std::pair<std::string, std::string>>;

/** Connection, sign-in, WAL and log, for the catalog's port. Throws for a port that is none. */
Settings server_settings(int port);
/** Those and what only the test cluster has: its data is thrown away at every start, so it need not survive a crash. */
Settings test_settings(int port);

std::vector<std::string> initdb_args(const std::string& data_dir, const std::string& password_file, const std::string& superuser);

/** Writes ludiars.conf and pg_hba.conf from scratch and has postgresql.conf include the first one last. Throws. */
void write_cluster_config(const std::string& data_dir, int port);
void write_test_cluster_config(const std::string& data_dir, int port);

/** False only when it is not there; one that this user may not look at (after provision) throws. */
bool path_exists(const std::string& path);
bool has_cluster(const std::string& data_dir);
/** Throws when the folder holds files but no cluster: initdb must not run over them. */
void assert_empty_or_missing(const std::string& data_dir);

} // namespace excubitor::local_postgres
