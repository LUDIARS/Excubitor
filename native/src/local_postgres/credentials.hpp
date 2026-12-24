// Domain: local-postgres
// The passwords Excubitor makes for the databases it runs itself, and the forms they are handed on in (src/local-postgres/
// credentials.ts, scram.ts and kvsUrl of src/garnet-app/acl.ts). No person types one.
#pragma once

#include <optional>
#include <string>

namespace excubitor::local_postgres {

/** 32 random bytes, base64url. */
std::string generate_password();

/** postgres://<role>:<password>@127.0.0.1:<port>/<database>. Throws for a port that is none. */
std::string database_url(const std::string& role, const std::string& password, int port, const std::string& database);
/** redis://<user>:<password>@127.0.0.1:<port> */
std::string kvs_url(const std::string& user, const std::string& password, int port);

/** A line for PGPASSFILE, for this address and port only. */
std::string pgpass_line(const std::string& role, const std::string& password, int port);

struct ScramOptions {
    /** 16 random bytes unless given. */
    std::optional<std::string> salt;
    int iterations = 4096;
};
/**
 * What Postgres stores for a password (SCRAM-SHA-256$...). `ALTER ROLE ... PASSWORD` keeps it as it is, so the server never sees
 * the password itself. Throws unless the password is 16 or more printable ASCII characters without spaces.
 */
std::string scram_verifier(const std::string& password, const ScramOptions& options = {});
/** Was it made from this password? */
bool verifier_matches(const std::string& verifier, const std::string& password);

} // namespace excubitor::local_postgres
