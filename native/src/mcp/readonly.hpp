// Domain: mcp-server
#pragma once

#include <lapilli/json.hpp>
#include <functional>
#include <cstdint>
#include <iosfwd>
#include <utility>
#include <string>
#include <string_view>

namespace excubitor::mcp {

// The transport must supply fresh, verified decisions, never values from the RPC body.
// No credentials, session lookup, networking or production grant source in this component.
struct Admission {
    bool authorized = false;
    bool owns_transport = false;
};
struct Snapshot {
    int status;
    lapilli::Json body;
};
// Only fixed paths chosen by the dispatcher. No write or arbitrary URL adapter.
using Read = std::function<Snapshot(std::string_view)>;
struct Response {
    int status;
    std::string type;
    std::string body;
};

// Stateless transports have no session deletion or persistent GET stream.
inline Response method_not_allowed() {
    return {405,"application/json",lapilli::json::stringify(lapilli::Json{
        {"jsonrpc","2.0"},{"id",nullptr},
        {"error",{{"code",-32000},{"message","Method not allowed (stateless MCP: POST のみ)"}}}})};
}

// A single complete stdio record including its LF. Empty output for notifications.
class Stdio {
public:
    std::string line(Admission admission, std::string_view record, const Read& read);
private:
    enum class Stage { initial, negotiated, ready };
    Stage stage_ = Stage::initial;
};

// The trusted launcher pins the backend port and a single session. Its admission
// callback must stay revoked after loss of that session. Neither comes from JSON.
using CheckAdmission = std::function<Admission()>;
bool serve_stdio(std::istream& input, std::ostream& output, std::uint16_t port,
                 const CheckAdmission& check);

// Stateless /mcp only, after request routing and browser policy verification.
// Media check flags are transport facts, not JSON fields.
struct HttpRequest {
    std::string_view method;
    bool json_content;
    bool accepts_json_and_sse;
    std::string_view body;
};
using JobList = std::function<Snapshot(bool active, int limit, int offset)>;
using JobStatus = std::function<Snapshot(std::string_view)>;
Response http(Admission admission, HttpRequest request, const Read& read,
              const JobList& jobs = {}, const JobStatus& status = {});

} // namespace excubitor::mcp
