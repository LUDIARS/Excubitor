// Domain: http-api
// Stage 6, fixture-only. No server, token verifier, file lookup or outbound client.
#pragma once
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <optional>
#include <functional>
#include <mutex>
#include <string_view>
#include <string>
#include <vector>

namespace excubitor::offline {
using lapilli::Json;

// Fresh transport facts from a trusted caller. No header values or credentials in replies.
struct Local {
    bool authorized = false;
    bool duplicate_headers = false;
    std::string peer, host;
    std::optional<std::string> origin, fetch_site;
    std::vector<std::string> header_names;
    unsigned short listener_port{};
};
struct Remote {
    enum class Proof { absent, invalid, verified };
    Proof proof = Proof::absent;
    bool enabled = false, origin_present = false, rate_allowed = false;
    std::string audience;
    std::vector<std::string> scopes;
};
struct Reply {
    int status;
    Json body;
    std::string challenge{};
    // Keep Markdown bytes separate from JSON, including a successful empty file.
    std::optional<std::string> markdown{};
    std::string_view content_type() const {
        return markdown ? "text/markdown; charset=utf-8" : "application/json";
    }
};
enum class Owner { none, node, isolated };

// One non-copyable coordinator per fixture. Release requires a matching generation.
struct ColabSelection;
struct PeerFixture;
class Reads {
    mutable std::mutex mutex_;
    Owner owner_ = Owner::none;
    std::uint64_t generation_ = 0;
    bool owns(std::uint64_t generation) const;
public:
    Reads() = default;
    Reads(const Reads&) = delete;
    Reads& operator=(const Reads&) = delete;
    std::optional<std::uint64_t> acquire(Owner owner);
    bool release(std::uint64_t generation);
    Reply remote(std::uint64_t generation, const Remote&, std::string_view method, std::string_view path,
                 std::string_view tool, const Json& services) const;
    Reply local(std::uint64_t generation, const Local&, std::string_view method, std::string_view path,
                const Json& snapshot, const std::function<Json()>& load_snapshot = {},
                const ColabSelection* selected = nullptr) const;
    // Pure generation-list projection only, not the full backup status endpoint.
    Reply peer_status(std::uint64_t generation,const Local&,std::string_view site,
                      std::string_view job,const PeerFixture&) const;
    Reply generations(std::uint64_t generation, const Local&, const Json& folders) const;
    Reply jobs(std::uint64_t generation, const Local&, const std::string& file, std::string_view suffix) const;
    Reply runs(std::uint64_t generation, const Local&, db::Database&, const std::string& task) const;
};
bool generation_stamp(std::string_view stamp);
bool release_identifier(std::string_view name);
} // namespace excubitor::offline
