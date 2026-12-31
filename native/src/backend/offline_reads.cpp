// Domain: http-api
#include "backend/release_list.hpp"
#include "backend/job_journal_read.hpp"
#include "backend/colab_receipt.hpp"
#include "backend/isolated_peer_status.hpp"
#include <lapilli/url.hpp>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cctype>
#include <limits>
#include <map>
#include <stdexcept>

namespace excubitor::offline {
namespace {
constexpr auto base = "https://fixture.invalid";
constexpr auto resource = "https://fixture.invalid/mcp";
constexpr auto prm = "/.well-known/oauth-protected-resource";
constexpr auto prm_path = "/.well-known/oauth-protected-resource/mcp";
Reply fail(int status, const char* reason) { return {status, Json{{"error",reason}}}; }
Reply rpc_error(int status, const char* message) {
    return {status, Json{{"jsonrpc","2.0"},{"error",{{"code",-32000},{"message",message}}},{"id",nullptr}}};
}
Reply text(const std::string& message, bool error = false) {
    Json result{{"content",Json::array({Json{{"type","text"},{"text",message}}})}};
    if (error) result["isError"] = true;
    return {200, result};
}

bool local_only(const Local& caller) {
    if (!caller.authorized || caller.duplicate_headers) return false;
    if (caller.peer != "127.0.0.1" && caller.peer != "::1" && caller.peer != "::ffff:127.0.0.1") return false;
    if (!caller.listener_port) return false;
    const auto suffix=":"+std::to_string(caller.listener_port);
    if (caller.host!="localhost"+suffix && caller.host!="127.0.0.1"+suffix && caller.host!="[::1]"+suffix) return false;
    if (caller.origin && *caller.origin != "http://" + caller.host) return false;
    if (caller.fetch_site && *caller.fetch_site != "same-origin" && *caller.fetch_site != "none") return false;
    for (auto name : caller.header_names) {
        for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name == "forwarded" || name == "x-forwarded-for" || name == "x-forwarded-host" ||
            name == "cf-connecting-ip" || name == "cf-access-jwt-assertion") return false;
    }
    return true;
}

// Fixture only. The caller supplies one scoped directory snapshot, never a path.
bool review_date(std::string_view name) {
    if (name.size() != 10) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (i == 4 || i == 7) {
            if (name[i] != '-') return false;
        } else if (name[i] < '0' || name[i] > '9') return false;
    }
    return true; // Node checks the spelling, not calendar validity.
}

bool review_metadata(const Json& value) {
    if (!value.is_object() || !value.contains("date") || !value.at("date").is_string()) return false;
    for (const auto& [key, field] : value.items()) {
        if (key == "date" || key == "weighted_score") {
            if (!field.is_string()) return false;
        } else if (key == "critical_count" || key == "high_count") {
            if (!field.is_number()) return false;
        } else if (key == "fix_pr") {
            if (!field.is_null() && !field.is_string()) return false;
        } else if (key == "scores") {
            if (!field.is_object() || !std::all_of(field.begin(), field.end(),
                [](const Json& score){ return score.is_string(); })) return false;
        } else return false;
    }
    return true;
}

bool review_repo(std::string_view repo) {
    constexpr std::string_view alnum = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    return !repo.empty() && repo.size() <= 64 && alnum.find(repo.front()) != alnum.npos &&
           repo.find("..") == repo.npos && repo.find_first_not_of(
               "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._-") == repo.npos;
}

Json read_latest(const Json& snapshot) {
    const auto& text = snapshot.at("latest_text");
    if (text.is_null() || snapshot.at("latest_failed").get<bool>()) return nullptr;
    return lapilli::json::try_parse(text.get_ref<const std::string&>()).value_or(Json(nullptr));
}

Reply review_file(std::string_view path, const Json& snapshot) {
    constexpr std::string_view files[] = {
        "REVIEW.md", "REVIEW_DESIGN.md", "REVIEW_VULNERABILITY.md",
        "REVIEW_IMPLEMENTATION.md", "REVIEW_MISSING_FEATURES.md", "REVIEW_QUALITY.md"
    };
    const auto first = path.find('/');
    if (first == path.npos || first == 0) return fail(404, "not_found");
    const auto second = path.find('/', first + 1);
    if (second == path.npos || second == first + 1 || second + 1 == path.size() ||
        path.find('/', second + 1) != path.npos) return fail(404, "not_found");
    const auto repo = path.substr(0, first);
    const auto date = path.substr(first + 1, second - first - 1);
    const auto file = path.substr(second + 1);
    if (!review_repo(repo) || !review_date(date) || std::ranges::find(files, file) == std::end(files))
        return fail(400, "invalid path");

    // A listing or a dates snapshot cannot supply a file. Never resolve paths here.
    if (!snapshot.contains("review_file")) return fail(404, "not_found");
    const auto& item = snapshot.at("review_file");
    if (item.at("repo") != Json(std::string(repo)) ||
        item.at("date") != Json(std::string(date)) ||
        item.at("file") != Json(std::string(file)))
        return fail(404, "not_found");
    const auto& state = item.at("state");
    if (state == "missing") return fail(404, "not_found");
    if (state == "failed")
        return {500, Json{{"error","internal_server_error"},{"message","review read unavailable"}}};
    if (state != "present") return fail(503, "snapshot_unavailable");
    return {200, nullptr, {}, item.at("text").get<std::string>()};
}

Reply listing_error() {
    return {500, Json{{"error","internal_server_error"},{"message","review listing unavailable"}}};
}

Reply review_dates(std::string_view repo, const Json& snapshot) {
    if (!review_repo(repo)) return fail(400, "invalid repo");
    if (snapshot.at("repo") != Json(std::string(repo))) return fail(503, "snapshot_unavailable");
    if (snapshot.at("listing_failed").get<bool>()) return listing_error();
    std::vector<std::string> dates;
    const auto& entries = snapshot.at("entries");
    if (!entries.is_null()) {
        for (const auto& entry : entries.get_ref<const Json::array_t&>()) {
            const auto& name = entry.at("name").get_ref<const std::string&>();
            if (review_date(name) && entry.at("directory").get<bool>()) dates.push_back(name);
        }
    }
    std::sort(dates.rbegin(), dates.rend());
    auto latest = read_latest(snapshot);
    if (!latest.is_null() && !review_metadata(latest)) return fail(503, "snapshot_unavailable");
    return {200, Json{{"repo",repo},{"dates",dates},{"latest",std::move(latest)}}};
}

using journal::primitive;
Reply review_index(const Json& snapshot) {
    // Never reflect an arbitrary filesystem root or enumerate a real workspace.
    if (snapshot.at("root") != "/fixture") return fail(503, "snapshot_unavailable");
    const auto& entries = snapshot.at("entries");
    std::map<std::string, const Json*> repos; // ASCII repo names sort as in JS Array.sort().
    if (!entries.is_null()) {
        if (snapshot.at("listing_failed").get<bool>()) return listing_error();
        for (const auto& entry : entries.get_ref<const Json::array_t&>()) {
            const auto& name = entry.at("name").get_ref<const std::string&>();
            if (!review_repo(name) || entry.at("directory").is_null()) continue;
            if (entry.at("stat_failed").get<bool>()) return listing_error();
            if (entry.at("directory").get<bool>() && !repos.emplace(name, &entry).second)
                return fail(503, "snapshot_unavailable");
        }
    }
    Json items = Json::array();
    for (const auto& [name, entry] : repos) {
        auto latest = read_latest(*entry);
        if (latest.is_null()) latest = Json::object();
        Json row{{"repo",name},{"latest_date",primitive(latest,"date")},
                 {"weighted_score",primitive(latest,"weighted_score")},
                 {"critical_count",primitive(latest,"critical_count",0)},
                 {"high_count",primitive(latest,"high_count",0)},{"fix_pr",primitive(latest,"fix_pr")}};
        for (const auto* key : {"latest_date","weighted_score","fix_pr"})
            if (!row.at(key).is_null() && !row.at(key).is_string()) return fail(503,"snapshot_unavailable");
        if (!row.at("critical_count").is_number() || !row.at("high_count").is_number())
            return fail(503,"snapshot_unavailable");
        items.push_back(std::move(row));
    }
    return {200,Json{{"items",std::move(items)},{"root","/fixture"}}};
}

Json services_view(const Json& services) {
    if (!services.is_array()) throw std::invalid_argument("array required");
    Json rows = Json::array();
    for (const auto& s : services) {
        const auto code = s.at("code").get<std::string>();
        if (code.empty() || code.size() > 64 || code.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") !=
            std::string::npos || code.find_first_of("._-") == 0) throw std::invalid_argument("code");
        Json tier = nullptr;
        if (s.contains("catalog_snapshot") && !s.at("catalog_snapshot").is_null())
            tier = primitive(s.at("catalog_snapshot"), "tier");
        // No configured actions in the read-only fixture. Never copy a caller-supplied policy.
        rows.push_back(Json{{"code",code},{"name",primitive(s,"name")},{"tier",tier},
                            {"state",primitive(s,"state","unknown")},{"health_ok",primitive(s,"health_ok")},
                            {"allowed_actions",Json::array()}});
    }
    return Json{{"services",rows}};
}

using journal::receipt;
using release_list::releases;
} // namespace

bool Reads::owns(std::uint64_t g) const { return owner_ == Owner::isolated && generation_ == g; }
std::optional<std::uint64_t> Reads::acquire(Owner next) {
    std::lock_guard lock(mutex_);
    if (owner_ != Owner::none || next == Owner::none || generation_ == std::numeric_limits<std::uint64_t>::max()) return {};
    owner_ = next;
    return ++generation_;
}
bool Reads::release(std::uint64_t g) {
    std::lock_guard lock(mutex_);
    if (owner_ == Owner::none || generation_ != g) return false;
    owner_ = Owner::none;
    return true;
}

Reply Reads::remote(std::uint64_t g, const Remote& caller, std::string_view method, std::string_view path,
                    std::string_view tool, const Json& services) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (method == "GET" && (path == prm || path == prm_path))
        return {200,Json{{"resource",resource},{"authorization_servers",Json::array({base})},
                         {"scopes_supported",Json::array({"excubitor.read","excubitor.control","excubitor.spawn"})},
                         {"bearer_methods_supported",Json::array({"header"})},
                         {"resource_name","Excubitor (LUDIARS service supervisor)"}}};
    if (path != "/mcp") return fail(404,"not_found");
    if (method != "POST") return rpc_error(405,"method not allowed (stateless MCP: POST only)");
    if (caller.origin_present) return rpc_error(403,"browser origins are not accepted");
    if (!caller.enabled) return rpc_error(503,"remote MCP is disabled");
    if (caller.proof != Remote::Proof::verified || caller.audience != resource) {
        bool missing = caller.proof == Remote::Proof::absent;
        auto r = rpc_error(401,missing ? "authorization required" : "invalid token");
        r.challenge = std::string("Bearer resource_metadata=\"") + base + prm_path + "\"";
        if (!missing) r.challenge += ", error=\"invalid_token\"";
        return r;
    }
    if (tool != "ex_list_services") return fail(403,"tool_not_available");
    if (std::find(caller.scopes.begin(), caller.scopes.end(), "excubitor.read") == caller.scopes.end())
        return text("refused: this connection was not granted the read scope",true);
    if (!caller.rate_allowed) return text("refused: rate limit exceeded; wait a minute",true);
    try { return text(lapilli::json::stringify(services_view(services),2)); }
    catch (const std::exception&) { return fail(503,"snapshot_unavailable"); }
}

Reply Reads::local(std::uint64_t g, const Local& caller, std::string_view method, std::string_view path,
                   const Json& input, const std::function<Json()>& load_snapshot,
                   const ColabSelection* selected) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (!local_only(caller)) return fail(403,path == "/api/v1/colab/site" ? "colab_loopback_required" : "loopback_required");
    if (method != "GET") return fail(405,"read_only");
    try {
        // Only the isolated readers load data here, after all local guards.
        std::optional<Json> loaded;
        if (load_snapshot && (path == "/api/v1/colab/site" || path == "/api/v1/releases" || path == "/api/v1/reviews" || path.starts_with("/api/v1/reviews/")))
            loaded.emplace(load_snapshot());
        const Json& snapshot = loaded ? *loaded : input;
        if (path == "/api/v1/reviews" && snapshot.contains("review_index"))
            return review_index(snapshot.at("review_index"));
        constexpr std::string_view reviews = "/api/v1/reviews/";
        if (path.starts_with(reviews)) {
            const auto repo = path.substr(reviews.size());
            if (repo.empty()) return fail(404, "not_found");
            if (repo.find('/') != repo.npos) return review_file(repo, snapshot);
            return review_dates(repo, snapshot);
        }
        constexpr std::string_view prefix = "/api/v1/aws-compute/jobs/";
        if (path.starts_with(prefix)) {
            const auto id = path.substr(prefix.size());
            if (id.empty() || id.size() > 64 || id.find_first_not_of("0123456789abcdef-") != std::string_view::npos ||
                snapshot.is_null() || snapshot.at("id") != Json(std::string(id))) return fail(404,"job_not_found");
            return {200,receipt(snapshot)};
        }
        if (path == "/api/v1/colab/site") {
            const bool enabled=snapshot.at("enabled").get<bool>();
            const bool ready=snapshot.at("ready").get<bool>();
            Json receipt=nullptr;
            if (!snapshot.at("job").is_null()) {
                if (!loaded || !selected || enabled || ready) return fail(503,"active_receipt_not_supported");
                receipt=colab_detail::project(snapshot.at("job"),*selected);
            }
            return {200,Json{{"enabled",enabled},{"ready",ready},{"job",std::move(receipt)}}};
        }
        if (path == "/api/v1/releases") return {200,releases(snapshot)};
        return fail(404,"not_found");
    } catch (const std::exception&) { return fail(503,"snapshot_unavailable"); }
}

Reply Reads::jobs(std::uint64_t g, const Local& caller, const std::string& file,
                  std::string_view suffix) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (!local_only(caller)) return fail(403,"loopback_required");
    auto result=journal::read_jobs(file,suffix);
    return {result.status,std::move(result.body)};
}

Reply Reads::runs(std::uint64_t g, const Local& caller, db::Database& db, const std::string& task) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (!local_only(caller)) return fail(403,"loopback_required");
    // Explicit columns only. Never select prompts, tails, URLs, verification output or errors.
    try {
        Json rows = Json::array();
        // Mirror the two Node query plans, including the task/created_at index on ties.
        const std::string select="SELECT id,error_task_id,service_code,state,created_at FROM auto_fix_runs ";
        const std::string order="ORDER BY created_at DESC LIMIT 50";
        const auto data=task.empty() ? db.all(select+order)
                                     : db.all(select+"WHERE error_task_id=?1 "+order,{task});
        for (const auto& row : data) {
            rows.push_back(Json{{"id",std::get<std::string>(row[0])},{"error_task_id",std::get<std::string>(row[1])},
                                {"service_code",std::get<std::string>(row[2])},{"state",std::get<std::string>(row[3])},
                                {"created_at",std::get<std::int64_t>(row[4])}});
        }
        return {200,Json{{"runs",rows}}};
    } catch (const std::exception&) { return fail(503,"snapshot_unavailable"); }
}

Reply Reads::generations(std::uint64_t g, const Local& caller, const Json& folders) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (!local_only(caller)) return fail(403,"loopback_required");
    if (!folders.is_object()) return fail(503,"snapshot_unavailable");
    try {
        std::vector<std::string> stamps;
        for (auto it = folders.begin(); it != folders.end(); ++it)
            if (generation_stamp(it.key())) stamps.push_back(it.key());
        std::sort(stamps.rbegin(),stamps.rend());
        Json rows = Json::array();
        for (const auto& stamp : stamps) {
            const auto& folder = folders.at(stamp);
            if (!folder.is_object()) return fail(503,"snapshot_unavailable");
            auto when = stamp.substr(0,4) + "-" + stamp.substr(4,2) + "-" + stamp.substr(6,5) +
                        ":" + stamp.substr(11,2) + ":" + stamp.substr(13,2) + ".000Z";
            Json row{{"stamp",stamp},{"createdAt",when},{"state","incomplete"},{"databases",Json::array()}};
            if (folder.contains("manifest")) {
                const auto& entries = folder.at("manifest").at("databases");
                if (!entries.is_array()) return fail(503,"snapshot_unavailable");
                row["state"] = "complete";
                for (const auto& item : entries) {
                    const auto& bytes = item.at("bytes");
                    if (!bytes.is_number_integer() || bytes < 0) return fail(503,"snapshot_unavailable");
                    row["databases"].push_back(Json{{"name",item.at("name").get<std::string>()},{"bytes",bytes}});
                }
            } else if (folder.contains("failed")) row["state"] = "failed";
            rows.push_back(std::move(row)); // No key identifiers, paths or error messages.
        }
        return {200,rows};
    } catch (const std::exception&) { return fail(503,"snapshot_unavailable"); }
}

bool generation_stamp(std::string_view s) {
    using namespace std::chrono;
    if (s.size()!=16 || s[8]!='T' || s[15]!='Z') return false;
    for (size_t i=0; i<15; ++i) if (i!=8 && (s[i]<'0' || s[i]>'9')) return false;
    auto number = [&](size_t at, size_t length=2) { return std::stoi(std::string(s.substr(at,length))); };
    return (year(number(0,4))/number(4)/number(6)).ok() && number(9)<24 && number(11)<60 && number(13)<60;
}

bool release_identifier(std::string_view s) { return release_list::release_identifier(s); }
} // namespace excubitor::offline

namespace excubitor::offline {
namespace {
bool peer_phase(const Json& v) {
    return colab_detail::phase(v) || v=="released";
}
bool peer_file(std::string name) {
    if (!colab_detail::identifier(name,120) || name.back()=='.') return false;
    name=name.substr(0,name.find('.'));
    for (auto& c:name) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (name=="con" || name=="prn" || name=="aux" || name=="nul") return false;
    return !(name.size()==4 && (name.starts_with("com") || name.starts_with("lpt")) &&
             name[3]>='1' && name[3]<='9');
}
bool peer_id(std::string_view id) {
    if (id.size()!=36 || id[14]!='4' || std::string_view("89ab").find(id[19])==id.npos) return false;
    for (std::size_t i=0;i<id.size();++i) {
        if (i==8 || i==13 || i==18 || i==23) { if (id[i]!='-') return false; }
        else if (std::string_view("0123456789abcdef").find(id[i])==id.npos) return false;
    }
    return true;
}
// The wire receipt has no request or authorization facts. Validate it directly,
// including released jobs, without synthesizing a local journal row.
Json peer_receipt(const Json& v,const ColabSelection& s) {
    using namespace colab_detail;
    require(v.is_object() && v.size()==11 && v.at("id")==s.id &&
            identifier(s.program,80) && v.at("programId")==s.program &&
            hex(s.revision,40) && v.at("sourceRevision")==s.revision &&
            v.at("gpu")==s.gpu && one(v.at("gpu"),{"T4","L4","G4","H100","A100"}) &&
            peer_phase(v.at("phase")) && number(v.at("createdAt")) && number(v.at("deadlineAt")));
    const auto& outcome=v.at("outcome");
    const auto& stop=v.at("stopReason");
    require(stop.is_null() || one(stop,{"cancelled","deadline","interrupted"}));
    require(outcome.is_null() || one(outcome,{"completed","failed","unknown","cancelled","deadline","interrupted"}));
    const auto& files=v.at("files");
    const auto& events=v.at("events");
    require(files.is_array() && files.size()<=9 && events.is_array() && events.size()<=10);
    for (const auto& f:files) {
        const auto name=f.at("name").get<std::string>();
        require(f.size()==3 && peer_file(name) && s.outputs.contains(name) &&
                number(f.at("bytes")) && f.at("bytes")<=16777216 &&
                hex(f.at("sha256").get<std::string>(),64));
    }
    for (const auto& e:events)
        require(e.size()==2 && number(e.at("at")) && peer_phase(e.at("phase")));
    return v;
}
} // namespace

Reply Reads::peer_status(std::uint64_t g,const Local& caller,std::string_view site,
                         std::string_view job,const PeerFixture& scope) const {
    std::lock_guard lock(mutex_);
    if (!owns(g)) return fail(503,"not_owner");
    if (!local_only(caller)) return fail(403,"colab_loopback_required");
    if (!scope.enabled || site!=scope.configured_site || site!=scope.registered_site ||
        !colab_detail::identifier(scope.configured_site,80)) return fail(404,"colab_site_not_registered");
    if (!peer_id(job) || job!=scope.selected.id) return fail(404,"colab_job_missing");
    try {
        const auto& response=scope.response.value();
        const auto& size=response.declared_size;
        constexpr std::size_t limit=32768;
        colab_detail::require(response.bytes.size()<=limit);
        if (!size.empty()) {
            std::size_t n=0;
            const auto result=std::from_chars(size.data(),size.data()+size.size(),n);
            colab_detail::require(result.ec==std::errc{} && result.ptr==size.data()+size.size() && n<=limit);
        }
        const auto value=lapilli::json::parse(response.bytes,{limit,4096,16});
        if (response.status==200) return {200,peer_receipt(value,scope.selected)};
        colab_detail::require(response.status>=400 && response.status<=599);
        if (value.is_object() && value.size()==1 && value.contains("error") && value.at("error").is_string()) {
            const auto code=value.at("error").get<std::string>();
            if (code.starts_with("colab_") && code.size()>6 && code.size()<=64 &&
                code.find_first_not_of("abcdefghijklmnopqrstuvwxyz_")==code.npos)
                return {response.status,Json{{"error",code}}};
        }
        return fail(response.status,"colab_site_rejected");
    } catch (...) { return fail(502,"colab_site_response_unverified"); }
}
} // namespace excubitor::offline
