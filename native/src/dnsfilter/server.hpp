// Domain: dns-filter
// The sockets of the DNS filter (src/dnsfilter/listener.ts, resolver.ts, upstream.ts): UDP and TCP on each address. A name
// under a rule is answered with "unknown"; every other query goes to the one upstream as it came, over the same transport, and
// its answer comes back once it is known to belong to the query.
#pragma once

#include "dnsfilter/query_log.hpp"
#include "dnsfilter/rules.hpp"
#include "dnsfilter/settings.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {

struct ServerDeps {
    std::function<Decision(const std::string& name)> decide;
    std::function<void(QueryRecord record)> record;
    /** A query that is not in the list: malformed, else refused. */
    std::function<void(bool malformed)> count;
    /** The addresses a name was found to have. */
    std::function<void(const std::string& name, const std::vector<std::string>& addresses)> on_answer;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

class Server {
public:
    Server(ServerSettings settings, ServerDeps deps);
    /** Closes everything; queries on their way are dropped. */
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    /** Opens every address or none. Throws std::runtime_error. */
    void start();
    [[nodiscard]] int in_flight() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::dnsfilter
