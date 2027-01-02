// Domain: mcp-server
#include "remote_mcp/tools.hpp"

#include "common/json_fields.hpp"
#include "mcp/arguments.hpp"
#include "remote_mcp/http.hpp"
#include "remote_mcp/policy.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <chrono>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <utility>

namespace excubitor::remote_mcp {
namespace {

using lapilli::http::ClientRequest;
using lapilli::http::ClientResponse;

constexpr std::size_t kTailLetters = 2000;
constexpr std::size_t kMostProblems = 50;

// The tools as tools/list gives them, but for "execution". {TEMPLATES} and {PROJECTS} are the config's.
constexpr const char* kTools[] = {
    R"~({"name":"ex_list_services","title":"サービス一覧","description":"Excubitor が管理するサービスの一覧と死活 (state / health_ok)、リモートから許可されている操作 (allowed_actions)。","annotations":{"readOnlyHint":true,"openWorldHint":false}})~",
    R"~({"name":"ex_service_status","title":"サービスの状態","description":"1 つのサービスの状態 (state / health / port / git / version) と、リモートから許可されている操作。","properties":{"code":0},"required":["code"],"annotations":{"readOnlyHint":true,"openWorldHint":false}})~",
    R"~({"name":"ex_overview","title":"全体の様子","description":"拠点ごとに、動いている・一部だけ・止まっているサービスの数と、起動しておくはずなのに動いていないもの (needs_attention)。最後の巡回の結果で、呼んでも新しく調べない。stale が true の拠点は情報が古い。","annotations":{"readOnlyHint":true,"openWorldHint":false}})~",
    R"~({"name":"ex_recent_problems","title":"最近の異常","description":"未対応のエラーの一覧 (サービス・重さ・回数・最初と最後の時刻)。新しい順に最大 50 件。ログの中身は返さない。","annotations":{"readOnlyHint":true,"openWorldHint":false}})~",
    R"~({"name":"ex_start_service","title":"サービスを起動","description":"サービスを起動する。許可リストにあるサービスだけ。","properties":{"code":0},"required":["code"],"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}})~",
    R"~({"name":"ex_restart_service","title":"サービスを再起動","description":"サービスを再起動する。2 段階: confirm_token 無しで呼ぶと対象と確認 token (60 秒・1 回限り) を返す。ユーザに確認してから、その token を付けてもう一度呼ぶと実行する。","properties":{"code":0,"confirm_token":{"type":"string","maxLength":128,"description":"1 回目の呼び出しで返った確認 token"}},"required":["code"],"annotations":{"readOnlyHint":false,"destructiveHint":true,"idempotentHint":false,"openWorldHint":false}})~",
    R"~({"name":"cc_spawn_session","title":"AI セッションを起動 (Concordia)","description":"Concordia のテンプレートから AI セッション (grok / Gemini など、provider はテンプレートが決める) を起動する。使えるテンプレート: {TEMPLATES}。プロジェクト: {PROJECTS}。","properties":{"template":{"type":"string","minLength":1,"maxLength":128,"description":"Concordia の spawn テンプレート名"},"project":{"type":"string","minLength":1,"maxLength":128,"description":"プロジェクト名"},"prompt":{"type":"string","minLength":1,"maxLength":20000,"description":"セッションへの最初の指示"},"model":{"type":"string","minLength":1,"maxLength":128,"description":"テンプレート既定から変えるときのモデル名"}},"required":["template","project","prompt"],"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":true}})~",
};

const Json& service_code_schema() {
    static const Json schema = lapilli::json::parse(R"~({"type":"string","pattern":"^[a-z0-9][a-z0-9._-]{0,63}$","description":"サービスコード (例: concordia)"})~");
    return schema;
}

std::vector<Json> read_tools() {
    constexpr const char* draft = "http://json-schema.org/draft-07/schema#";
    std::vector<Json> all;
    for (const char* text : kTools) {
        const Json written = lapilli::json::parse(text);
        Json schema = Json::object();
        schema["type"] = "object";
        schema["properties"] = Json::object();
        if (written.contains("properties")) {
            schema["properties"] = written["properties"];
            if (written["properties"].contains("code")) schema["properties"]["code"] = service_code_schema();
            schema["required"] = written["required"];
            schema["additionalProperties"] = false;
            schema["$schema"] = draft;
        }
        Json tool = Json::object();
        for (const char* key : {"name", "title", "description"}) tool[key] = written[key];
        tool["inputSchema"] = std::move(schema);
        tool["annotations"] = written["annotations"];
        tool["execution"] = Json::object();
        tool["execution"]["taskSupport"] = "forbidden";
        all.push_back(std::move(tool));
    }
    return all;
}

const std::vector<Json>& tools() {
    static const std::vector<Json> all = read_tools();
    return all;
}

bool takes_arguments(const Json& tool) { return tool["inputSchema"].contains("required"); }

std::string joined(const std::vector<std::string>& words) {
    std::string out;
    for (const std::string& word : words) out += (out.empty() ? "" : ", ") + word;
    return out.empty() ? "(なし)" : out;
}

void fill_in(std::string& text, const std::string& name, const std::string& value) { text.replace(text.find(name), name.size(), value); }

Json shown(const Json& data, bool error = false) { return mcp::text_result(lapilli::json::stringify(data, 2), error); }
Json refused(const std::string& why) { return mcp::text_result("refused: " + why, true); }
Json failed(const std::string& why) { return mcp::text_result("error: " + why, true); }

/** The value, or null when it is missing. */
Json or_null(const Json& object, const char* key) { return object.is_object() && object.contains(key) ? object[key] : Json(nullptr); }

Json iso_or_null(const Json& ms) {
    if (!ms.is_number()) return nullptr;
    return iso_time(static_cast<long long>(lapilli::json::js_number_value(ms)));
}

/** What the outside sees of a service: no folder, environment or pid. */
Json summary_of(const Config& config, const Json& service) {
    const Json snapshot = or_null(service, "catalog_snapshot");
    Json out = Json::object();
    out["code"] = service["code"];
    out["name"] = or_null(service, "name");
    out["tier"] = or_null(snapshot, "tier");
    const Json state = or_null(service, "state");
    out["state"] = state.is_null() ? Json("unknown") : state;
    out["health_ok"] = or_null(service, "health_ok");
    out["allowed_actions"] = Json(allowed_actions(config, service["code"].get<std::string>()));
    return out;
}

Json detail_of(const Config& config, const Json& service) {
    Json out = summary_of(config, service);
    const Json disabled = or_null(or_null(service, "catalog_snapshot"), "disabled");
    out["disabled"] = disabled.is_null() ? Json(false) : disabled;
    for (const char* key : {"health_detail", "port", "git_branch", "git_hash", "package_version"}) out[key] = or_null(service, key);
    out["updated_at"] = iso_or_null(or_null(service, "updated_at"));
    return out;
}

Json tail_of(const Json& value) {
    if (!value.is_string() || value.get<std::string>().empty()) return nullptr;
    const std::string text = value.get<std::string>();
    const std::u16string wide = lapilli::text::to_utf16(text);
    if (wide.size() <= kTailLetters) return text;
    return "…" + lapilli::text::to_utf8(std::u16string_view(wide).substr(wide.size() - kTailLetters));
}

/** One site of /api/v1/overview: counts, and what should run and does not. */
Json site_view(const Json& site) {
    Json counts = Json::object();
    for (const char* state : {"up", "partial", "down"}) counts[state] = 0;
    Json attention = Json::array();
    const Json services = or_null(site, "services");
    int unknown = 0;
    const bool unavailable = fields::is_true(site, "stale") || !fields::boolean(site, "connected").value_or(true);
    for (const Json& group : services) {
        if (unavailable) {
            ++unknown;
            continue;
        }
        const std::string state = fields::text(group, "state").value_or("unknown");
        Json not_running = Json::array();
        const Json components = or_null(group, "components");
        if (components.is_array()) {
            for (const Json& component : components) {
                if (!fields::is_true(component, "disabled") && fields::boolean(component, "observed").value_or(true) &&
                    or_null(component, "state") == "down") not_running.push_back(or_null(component, "code"));
            }
        }
        if (!counts.contains(state) ||
            (state == "down" && !fields::boolean(group, "observed").value_or(true) && not_running.empty())) {
            ++unknown;
            continue;
        }
        counts[state] = counts[state].get<int>() + 1;
        if (state == "up" || not_running.empty() || !fields::is_true(group, "startup")) continue;
        Json one = Json::object();
        for (const char* key : {"code", "name", "state"}) one[key] = or_null(group, key);
        one["not_running"] = std::move(not_running);
        attention.push_back(std::move(one));
    }
    if (unknown != 0) counts["unknown"] = unknown;
    Json out = Json::object();
    for (const char* key : {"name", "local", "connected", "stale"}) out[key] = or_null(site, key);
    out["checked_at"] = iso_or_null(or_null(site, "checked_at"));
    out["services"] = std::move(counts);
    out["needs_attention"] = std::move(attention);
    return out;
}

Json problem_view(const Json& task) {
    Json out = Json::object();
    out["service"] = or_null(task, "service_code");
    out["severity"] = or_null(task, "severity");
    out["count"] = or_null(task, "occurrence_count");
    out["first_seen_at"] = iso_or_null(or_null(task, "first_seen_at"));
    out["last_seen_at"] = iso_or_null(or_null(task, "last_seen_at"));
    return out;
}

struct Answer {
    int status = 0;
    Json body;
};

/** One call with everything it needs. */
class Call {
public:
    Call(const ToolDeps& deps, const std::string& tool, const std::string& subject, const std::vector<std::string>& scopes, Json arguments,
         const std::atomic<bool>* cancel)
        : deps_(deps), tool_(tool), subject_(subject), scopes_(scopes), arguments_(std::move(arguments)), cancel_(cancel) {}

    Json run() {
        const std::string kind = tool_ == "cc_spawn_session" ? "spawn" : tool_ == "ex_start_service" || tool_ == "ex_restart_service" ? "control" : "read";
        if (!has_scope(scopes_, kind)) {
            audit("denied", {{"reason", "insufficient_scope"}});
            return refused("this connection was not granted the " + kind + " scope");
        }
        if (!deps_.limiter->take(kind)) {
            audit("denied", {{"reason", "rate_limited"}});
            return refused("rate limit exceeded; wait a minute");
        }
        if (kind == "spawn") return spawn();
        return kind == "control" ? control() : read();
    }

private:
    const ToolDeps& deps_;
    const std::string& tool_;
    const std::string& subject_;
    const std::vector<std::string>& scopes_;
    Json arguments_;
    const std::atomic<bool>* cancel_;

    [[nodiscard]] const Config& config() const { return *deps_.config; }
    [[nodiscard]] std::string word(const char* key) const { return arguments_.contains(key) ? arguments_[key].get<std::string>() : std::string(); }

    void audit(const std::string& outcome, std::initializer_list<std::pair<const char*, Json>> more = {}) const {
        Json event = Json::object();
        event["event"] = "tool";
        event["tool"] = tool_;
        event["subject"] = subject_;
        event["outcome"] = outcome;
        for (const auto& [key, value] : more) event[key] = value;
        deps_.audit(event);
    }

    Answer ask(const std::string& method, const std::string& base, const std::string& path, const std::optional<Json>& body, std::chrono::seconds timeout,
               lapilli::http::Headers headers = {}) const {
        ClientRequest request;
        request.method = method;
        request.url = base + path;
        request.redirect = lapilli::http::RedirectMode::error;
        request.timeout = timeout;
        request.max_body = 64u << 20;
        request.headers = std::move(headers);
        // What only reads ends with the client; a change goes on to its end, whoever still listens.
        if (!body) request.cancel = cancel_;
        if (body) {
            request.headers.emplace_back("content-type", "application/json");
            request.headers.emplace_back("x-excubitor-actor", "remote-mcp:" + subject_);
            request.body = lapilli::json::stringify(*body);
        }
        ClientResponse response;
        try {
            response = deps_.fetch(request);
        } catch (const std::exception& error) {
            throw std::runtime_error("downstream unreachable: " + base + " (" + error.what() + ")");
        }
        lapilli::json::JsonLimits limits;
        limits.max_bytes = 64u << 20;
        if (auto parsed = lapilli::json::try_parse(response.body, limits, nullptr)) return {response.status, std::move(*parsed)};
        const std::u16string wide = lapilli::text::to_utf16(response.body);
        return {response.status, lapilli::text::to_utf8(std::u16string_view(wide).substr(0, 2000))};
    }

    Json ask_excubitor(const std::string& path) const {
        Answer answer = ask("GET", config().excubitor_url, path, std::nullopt, std::chrono::seconds(10));
        if (answer.status != 200) throw std::runtime_error("Excubitor GET " + path.substr(0, path.find('?')) + " → " + std::to_string(answer.status));
        return std::move(answer.body);
    }

    /** nullopt for a service nobody knows. */
    std::optional<Json> service(const std::string& code) const {
        const std::string path = "/api/v1/services/" + lapilli::url::encode_uri_component(code);
        Answer answer = ask("GET", config().excubitor_url, path, std::nullopt, std::chrono::seconds(10));
        if (answer.status == 404) return std::nullopt;
        if (answer.status != 200 || !answer.body.is_object() || !answer.body.contains("code")) {
            throw std::runtime_error("Excubitor GET /api/v1/services/" + code + " → " + std::to_string(answer.status));
        }
        return std::move(answer.body);
    }

    Json read() const {
        const std::string code = word("code");
        try {
            Json out = Json::object();
            if (tool_ == "ex_list_services") {
                const Json answer = ask_excubitor("/api/v1/services");
                const Json services = or_null(answer, "services");
                if (!services.is_array()) throw std::runtime_error("Excubitor returned no services array");
                out["services"] = Json::array();
                for (const Json& one : services) out["services"].push_back(summary_of(config(), one));
            } else if (tool_ == "ex_overview") {
                const Json answer = ask_excubitor("/api/v1/overview");
                out["generated_at"] = iso_or_null(or_null(answer, "generated_at"));
                out["sites"] = Json::array();
                const Json sites = or_null(answer, "sites");
                for (const Json& site : sites) out["sites"].push_back(site_view(site));
            } else if (tool_ == "ex_recent_problems") {
                const Json answer = ask_excubitor("/api/v1/error-tasks?state=open");
                const Json tasks = or_null(answer, "tasks");
                if (!tasks.is_array()) throw std::runtime_error("Excubitor returned no tasks array");
                out["open"] = tasks.size();
                out["problems"] = Json::array();
                for (std::size_t i = 0; i < tasks.size() && i < kMostProblems; ++i) out["problems"].push_back(problem_view(tasks[i]));
            } else {
                const auto found = service(code);
                audit("ok", {{"code", code}});
                return found ? shown(detail_of(config(), *found)) : refused("unknown service: " + code);
            }
            audit("ok");
            return shown(out);
        } catch (const std::exception& error) {
            if (code.empty()) audit("error", {{"reason", error.what()}});
            else audit("error", {{"code", code}, {"reason", error.what()}});
            return failed(error.what());
        }
    }

    Json control() const {
        const std::string code = word("code");
        const std::string action = tool_ == "ex_start_service" ? "start" : "restart";
        if (const auto why = control_refusal(config(), code, action)) {
            audit("denied", {{"code", code}, {"reason", *why}});
            return refused(*why);
        }
        if (action == "start") return change(code, action);
        const std::string token = word("confirm_token");
        if (token.empty()) return ask_to_confirm(code, action);
        const auto confirmed = deps_.confirms->take(token);
        if (!confirmed || *confirmed != Confirmed{subject_, code, action}) {
            audit("denied", {{"code", code}, {"action", action}, {"reason", "confirm_token_invalid"}});
            return refused("confirm_token is invalid, expired, already used, or for a different service/action");
        }
        return change(code, action);
    }

    Json ask_to_confirm(const std::string& code, const std::string& action) const {
        Json state = nullptr;
        try {
            if (const auto found = service(code)) state = or_null(*found, "state");
        } catch (const std::exception&) {
            // The question can be asked without it.
        }
        Json out = Json::object();
        out["confirmation_required"] = true;
        out["code"] = code;
        out["action"] = action;
        out["current_state"] = std::move(state);
        out["confirm_token"] = deps_.confirms->put({subject_, code, action});
        out["expires_in_sec"] = kConfirmTtlMs / 1000;
        out["next"] = "Ask the user to confirm " + action + " of " + code + ", then call " + tool_ + " again with this confirm_token.";
        audit("pending_confirmation", {{"code", code}, {"action", action}});
        return shown(out);
    }

    Json change(const std::string& code, const std::string& action) const {
        try {
            Json body = Json::object();
            body["action"] = action;
            // claude.ai gives a call 240 s; the entrance in front may give less (remote_mcp.control_timeout_sec).
            const Answer answer = ask("POST", config().excubitor_url, "/api/v1/services/" + lapilli::url::encode_uri_component(code) + "/control", body,
                                      std::chrono::seconds(config().control_timeout_sec));
            const Json exit_code = or_null(answer.body, "exit_code");
            const Json error = or_null(answer.body, "error");
            const bool ok = or_null(answer.body, "ok") == true;
            Json out = Json::object();
            out["code"] = code;
            out["action"] = action;
            out["ok"] = ok;
            out["http_status"] = answer.status;
            out["exit_code"] = exit_code.is_number() ? exit_code : Json(nullptr);
            out["error"] = error.is_string() ? error : Json(nullptr);
            out["stdout_tail"] = tail_of(or_null(answer.body, "stdout"));
            out["stderr_tail"] = tail_of(or_null(answer.body, "stderr"));
            audit(ok ? "ok" : "error", {{"code", code}, {"action", action}, {"http_status", answer.status}});
            return shown(out, !ok);
        } catch (const std::exception& error) {
            // Nobody knows what came of it: the state is to be looked at before it is asked for again.
            audit("error", {{"code", code}, {"action", action}, {"reason", error.what()}});
            return failed(std::string(error.what()) + ". The outcome is unknown: check ex_service_status before retrying.");
        }
    }

    Json spawn() const {
        const std::string spawn_template = word("template");
        const std::string project = word("project");
        const std::string prompt = word("prompt");
        const Json length = lapilli::text::to_utf16(prompt).size();
        const std::string hash = lapilli::crypto::sha256_hex(prompt);
        if (const auto why = spawn_refusal(config(), spawn_template, project)) {
            audit("denied", {{"template", spawn_template}, {"project", project}, {"reason", *why}, {"prompt_length", length}, {"prompt_sha256", hash}});
            return refused(*why);
        }
        try {
            if (!config().concordia_url || !config().concordia_caller_token) throw std::runtime_error("Concordia is not configured");
            Json body = Json::object();
            for (const char* key : {"template", "project", "prompt", "model"}) {
                if (arguments_.contains(key)) body[key] = arguments_[key];
            }
            body["mode"] = "tab";
            const Answer answer = ask("POST", *config().concordia_url, "/v1/admin/spawn-session", body, std::chrono::seconds(60),
                                      {{"x-concordia-remote-caller", *config().concordia_caller_token}});
            const bool ok = answer.status >= 200 && answer.status < 300;
            audit(ok ? "ok" : "error", {{"template", spawn_template}, {"project", project}, {"model", or_null(arguments_, "model")}, {"http_status", answer.status},
                                        {"prompt_length", length}, {"prompt_sha256", hash}});
            Json out = Json::object();
            out["ok"] = ok;
            out["http_status"] = answer.status;
            out["result"] = answer.body;
            return shown(out, !ok);
        } catch (const std::exception& error) {
            audit("error", {{"template", spawn_template}, {"project", project}, {"reason", error.what()}, {"prompt_length", length}, {"prompt_sha256", hash}});
            return failed(std::string(error.what()) + ". The outcome is unknown: do not resend; check Concordia first.");
        }
    }
};

/** Whether the config lets the tool do anything at all. */
bool offered(const Config& config, const std::string& name) {
    if (name == "ex_start_service") return ever_allowed(config, "start");
    if (name == "ex_restart_service") return ever_allowed(config, "restart");
    if (name == "cc_spawn_session") return !config.spawn_templates.empty() && !config.spawn_projects.empty();
    return true;
}

} // namespace

RemoteTools::RemoteTools(ToolDeps deps, std::string subject, std::vector<std::string> scopes)
    : deps_(std::move(deps)), subject_(std::move(subject)), scopes_(std::move(scopes)) {
    if (!deps_.fetch) deps_.fetch = [](const ClientRequest& request) { return lapilli::http::fetch(request); };
}

Json RemoteTools::info() const {
    Json out = Json::object();
    out["name"] = "excubitor-remote";
    out["version"] = "0.2.0";
    return out;
}

Json RemoteTools::list() const {
    Json out = Json::array();
    for (const Json& tool : tools()) {
        const std::string name = tool["name"].get<std::string>();
        if (!offered(*deps_.config, name)) continue;
        Json one = tool;
        if (name == "cc_spawn_session") {
            std::string text = one["description"].get<std::string>();
            fill_in(text, "{TEMPLATES}", joined(deps_.config->spawn_templates));
            fill_in(text, "{PROJECTS}", joined(deps_.config->spawn_projects));
            one["description"] = text;
        }
        out.push_back(std::move(one));
    }
    return out;
}

Json RemoteTools::call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel) const {
    const Json* tool = nullptr;
    for (const Json& one : tools()) {
        if (one["name"] == name && offered(*deps_.config, name)) tool = &one;
    }
    if (tool == nullptr) return mcp::no_such_tool(name);
    mcp::CheckedArguments checked;
    if (takes_arguments(*tool)) {
        checked = mcp::check_arguments((*tool)["inputSchema"], arguments);
        if (!checked.problems.empty()) return mcp::bad_arguments(name, checked.message());
    }
    return Call(deps_, name, subject_, scopes_, std::move(checked.values), cancel).run();
}

} // namespace excubitor::remote_mcp
