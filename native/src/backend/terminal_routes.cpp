#include "backend/terminal_routes.hpp"

#include "catalog/zod.hpp"
#include "common/node_path.hpp"
#include "terminal/ssh.hpp"

#include <lapilli/url.hpp>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <utility>

namespace excubitor::backend {
namespace {

using lapilli::Json;
using terminal::Profile;
using terminal::TerminalError;

constexpr std::size_t kMostBody = 300'000;
constexpr int kMostRunning = 4;

LocalResponse refused(const std::string& code, int status = 400) { return json_response(Json{{"error", code}}, status); }

/** Counts the SSH connections that are open. */
class Slot {
public:
    explicit Slot(std::atomic<int>& running) : running_(running), taken_(running.fetch_add(1) < kMostRunning) {}
    ~Slot() { running_.fetch_sub(1); }
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;
    [[nodiscard]] bool taken() const { return taken_; }

private:
    std::atomic<int>& running_;
    bool taken_;
};

/** The body; a TerminalError stands for what c.req.json() throws. */
Json body_of(const ApiRequest& request) {
    auto body = lapilli::json::try_parse(request.http.body, {}, nullptr);
    if (!body) throw std::runtime_error("the body is no JSON");
    return std::move(*body);
}

class TerminalRoutes {
public:
    explicit TerminalRoutes(TerminalRoutesDeps deps)
        : deps_(std::move(deps)), profiles_(node_path::join(deps_.vault_dir, "terminal-connections.json")),
          credentials_(deps_.credentials ? deps_.credentials : std::make_shared<vault::SharedVault>(node_path::join(deps_.vault_dir, "terminal-credentials"))) {}

    /** What stands in front of every route, and its errors as codes. */
    LocalResponse answer(const ApiRequest& request, LocalResponse (TerminalRoutes::*work)(const ApiRequest&)) {
        if (!is_local_terminal_request(request.http) || request.http.header("x-excubitor-terminal") != "1") return refused("local_terminal_only", 403);
        if (request.http.body.size() > kMostBody) {
            LocalResponse too_long;
            too_long.status = 413;
            too_long.content_type = "text/plain;charset=UTF-8";
            too_long.body = "Payload Too Large";
            return too_long;
        }
        std::string code = "terminal_operation_failed";
        try {
            return (this->*work)(request);
        } catch (const TerminalError& error) {
            code = error.what();
        } catch (const std::exception&) {
            // Not logged: it could hold a command, its output or a credential.
        }
        deps_.log(40, "terminal request failed", Json{{"code", code}});
        return refused(code);
    }

    LocalResponse list(const ApiRequest&) {
        std::lock_guard lock(mutex_);
        Json all = Json::array();
        for (const Profile& profile : profiles_.list()) all.push_back(profile.to_json());
        return json_response(Json{{"profiles", std::move(all)}});
    }

    LocalResponse put(const ApiRequest& request) {
        const Json body = body_of(request);
        std::optional<Profile> profile;
        std::optional<terminal::Credentials> given;
        if (body.is_object() && body.contains("profile")) {
            profile = terminal::parse_profile(body["profile"]);
            const bool sent = body.contains("credentials");
            if (sent) given = terminal::parse_credentials(body["credentials"]);
            if ((sent && !given) || body.size() != (sent ? 2U : 1U)) profile.reset();
        }
        if (!profile || profile->id != request.param("id")) return refused("invalid_profile");
        (void)terminal::resolve_address(profile->target, deps_.resolver);
        if (given) terminal::save_credentials(*credentials_, profile->id, *given, deps_.now_ms());
        std::lock_guard lock(mutex_);
        profiles_.put(*profile);
        return json_response(Json{{"ok", true}});
    }

    LocalResponse remove(const ApiRequest& request) {
        const auto profile = find(request);
        if (!profile) return refused("profile_not_found", 404);
        terminal::remove_credentials(*credentials_, profile->id);
        std::lock_guard lock(mutex_);
        profiles_.remove(profile->id);
        return json_response(Json{{"ok", true}});
    }

    LocalResponse import_vault(const ApiRequest& request) {
        const auto profile = find(request);
        if (!profile) return refused("profile_not_found", 404);
        return json_response(terminal::import_legacy_credentials(*credentials_, *deps_.environment, profile->id, deps_.now_ms()));
    }

    LocalResponse inspect(const ApiRequest& request) {
        const auto target = terminal::parse_target(body_of(request));
        if (!target) return refused("invalid_target");
        const Slot slot(running_);
        if (!slot.taken()) return refused("terminal_busy", 429);
        const std::string address = terminal::resolve_address(*target, deps_.resolver);
        return json_response(Json{{"address", address}, {"hostKey", terminal::read_host_key(address, target->port)}});
    }

    LocalResponse exec(const ApiRequest& request) {
        const auto profile = find(request);
        if (!profile) return refused("profile_not_found", 404);
        static const zod::SchemaPtr schema = zod::object({{"command", zod::refined(zod::string({.min = 1, .max = 16384}),
                                                                                   [](const Json& text) { return text.get_ref<const std::string&>().find('\0') == std::string::npos; }, "Invalid input")},
                                                          {"timeoutMs", zod::with_default(zod::number({.integer = true, .min = 1000, .max = 120000}), 30000)}},
                                                         true);
        zod::Context context;
        const auto body = zod::safe_parse(*schema, body_of(request), context);
        if (!body) return refused("invalid_command");
        const Slot slot(running_);
        if (!slot.taken()) return refused("terminal_busy", 429);
        const std::string operation = deps_.new_id();
        deps_.log(30, "terminal command started", Json{{"operationId", operation}, {"profileId", profile->id}});
        const std::string address = terminal::resolve_address(profile->target, deps_.resolver);
        const auto credentials = terminal::resolve_credentials(*credentials_, *profile);
        const auto result = terminal::run_command(address, *profile, credentials, (*body)["command"].get<std::string>(),
                                                  std::chrono::milliseconds((*body)["timeoutMs"].get<long long>()), request.http.connected);
        deps_.log(30, "terminal command finished",
                  Json{{"operationId", operation}, {"profileId", profile->id}, {"exitCode", result.exit_code ? Json(*result.exit_code) : Json(nullptr)}});
        Json out = Json{{"operationId", operation}};
        out.update(result.to_json());
        return json_response(out);
    }

private:
    std::optional<Profile> find(const ApiRequest& request) {
        std::lock_guard lock(mutex_);
        return profiles_.get(request.param("id"));
    }

    TerminalRoutesDeps deps_;
    std::mutex mutex_;
    terminal::ProfileStore profiles_;
    std::shared_ptr<vault::SharedVault> credentials_;
    std::atomic<int> running_{0};
};

} // namespace

bool is_local_terminal_request(const LocalRequest& request) {
    const auto url = lapilli::url::parse("http://" + request.header("host").value_or("") + "/");
    if (!url || (url->hostname != "localhost" && url->hostname != "127.0.0.1" && url->hostname != "[::1]")) return false;
    const std::string origin = request.header("origin").value_or("");
    return origin.empty() || origin == url->origin();
}

void add_terminal_routes(ApiRouter& router, TerminalRoutesDeps deps) {
    const auto routes = std::make_shared<TerminalRoutes>(std::move(deps));
    const auto add = [&](const char* method, const std::string& path, LocalResponse (TerminalRoutes::*work)(const ApiRequest&)) {
        router.add(method, "/api/v1/terminal/" + path, [routes, work](const ApiRequest& request) { return routes->answer(request, work); });
    };
    add("GET", "profiles", &TerminalRoutes::list);
    add("PUT", "profiles/:id", &TerminalRoutes::put);
    add("DELETE", "profiles/:id", &TerminalRoutes::remove);
    add("POST", "profiles/:id/import-vault", &TerminalRoutes::import_vault);
    add("POST", "inspect", &TerminalRoutes::inspect);
    add("POST", "profiles/:id/exec", &TerminalRoutes::exec);
}

} // namespace excubitor::backend
