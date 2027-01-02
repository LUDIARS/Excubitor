// Domain: http-api
#include "backend/log_routes.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "log/log_query.hpp"
#include "log/vestigium.hpp"
#include "process/process_log.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>

namespace excubitor::backend {
namespace {

using lapilli::Json;

/** What waits for a slow reader; beyond it the oldest lines go. */
constexpr std::size_t kMaxWaiting = 10000;
constexpr int kMaxQueries = 2;
constexpr double kMaxQueryLines = 5000;

const std::vector<std::string>& levels() {
    static const std::vector<std::string> kLevels{"trace", "debug", "info", "warn", "error", "fatal"};
    return kLevels;
}

/** `?codes=a,b,c` in their order; unset when it names none. */
std::optional<std::vector<std::string>> codes_of(const ApiRequest& request) {
    std::vector<std::string> codes;
    for (const auto& item : lapilli::text::js_split(request.query_value("codes").value_or(""), ",")) {
        std::string code = lapilli::text::js_trim(item);
        if (!code.empty() && std::find(codes.begin(), codes.end(), code) == codes.end()) codes.push_back(std::move(code));
    }
    return codes.empty() ? std::nullopt : std::optional(std::move(codes));
}

std::optional<std::set<std::string>> as_set(const std::optional<std::vector<std::string>>& codes) {
    return codes ? std::optional(std::set<std::string>(codes->begin(), codes->end())) : std::nullopt;
}

std::size_t limit_of(const ApiRequest& request, double fallback, double maximum) {
    const auto raw = request.query_value("limit");
    const double value = raw ? lapilli::js_math::js_to_number(*raw) : fallback;
    return static_cast<std::size_t>(std::ceil(std::clamp(std::isfinite(value) ? value : fallback, 1.0, maximum)));
}

LocalResponse lines_response(const std::vector<log::BufferedLine>& lines) {
    Json logs = Json::array();
    for (const auto& line : lines) logs.push_back(line.to_json());
    return json_response(Json{{"logs", std::move(logs)}});
}

std::string event_text(const char* event, const std::string& data) { return std::string("event: ") + event + "\ndata: " + data + "\n\n"; }

/** streamFiltered: every line the filter takes, as it comes; a ping after 15 quiet seconds. */
LocalResponse stream_lines(log::LogBus& bus, std::function<bool(const std::string& code)> wanted, Json open) {
    LocalResponse response;
    response.content_type = "text/event-stream";
    response.headers = {{"Cache-Control", "no-cache"}};
    response.stream = [&bus, wanted = std::move(wanted), open = std::move(open)](StreamWriter& writer) {
        struct Waiting {
            std::mutex mutex;
            std::condition_variable arrived;
            std::deque<log::LogLine> lines;
        } waiting;
        struct Subscription {
            log::LogBus& bus;
            std::uint64_t id;
            ~Subscription() { bus.unsubscribe(id); }
        };
        const auto take = [&wanted, &waiting](const log::LogLine& line) {
            if (!wanted(line.code)) return;
            {
                std::lock_guard lock(waiting.mutex);
                if (waiting.lines.size() >= kMaxWaiting) waiting.lines.pop_front();
                waiting.lines.push_back(line);
            }
            waiting.arrived.notify_one();
        };
        const Subscription subscription{bus, bus.subscribe(take)};
        if (!writer.write(event_text("open", lapilli::json::stringify(open)))) return;
        auto last_write = std::chrono::steady_clock::now();
        while (writer.open()) {
            std::deque<log::LogLine> lines;
            {
                std::unique_lock lock(waiting.mutex);
                waiting.arrived.wait_for(lock, std::chrono::seconds(1), [&] { return !waiting.lines.empty(); });
                lines.swap(waiting.lines);
            }
            std::string text;
            for (const auto& line : lines) {
                text += event_text("log", lapilli::json::stringify(Json{{"code", line.code}, {"channel", line.channel},
                                                                        {"ts", process::iso_time(line.ts)}, {"line", line.line}}));
            }
            if (text.empty()) {
                if (std::chrono::steady_clock::now() - last_write < std::chrono::seconds(15)) continue;
                text = event_text("ping", "1");
            }
            if (!writer.write(text)) return;
            last_write = std::chrono::steady_clock::now();
        }
    };
    return response;
}

/** cachedLlmLogs */
class LlmLogs {
public:
    LlmLogs(std::string logs_root, long long fresh_ms, std::function<long long()> now_ms)
        : logs_root_(std::move(logs_root)), fresh_ms_(fresh_ms), now_ms_(std::move(now_ms)) {}

    Json get(const std::optional<std::set<std::string>>& codes, std::size_t limit) {
        std::string key = std::to_string(limit);
        if (codes) {
            for (const auto& code : *codes) key += "," + code;
        }
        std::lock_guard lock(mutex_);
        const long long now = now_ms_();
        std::erase_if(cache_, [&](const auto& item) { return now - item.second.second >= fresh_ms_; });
        const auto found = cache_.find(key);
        if (found != cache_.end()) return found->second.first;
        Json logs = read(codes, limit);
        cache_[key] = {logs, now_ms_()};
        return logs;
    }

private:
    [[nodiscard]] Json read(const std::optional<std::set<std::string>>& codes, std::size_t limit) const {
        std::vector<log::Record> records;
        for (const auto& code : log::service_folders(logs_root_)) {
            if (codes && codes->count(code) == 0) continue;
            auto own = log::recent_records(node_path::join(logs_root_, code), {"llm"}, limit);
            records.insert(records.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
        }
        std::stable_sort(records.begin(), records.end(), [](const auto& a, const auto& b) { return a.ts > b.ts; });
        Json logs = Json::array();
        for (std::size_t i = 0; i < std::min(limit, records.size()); ++i) logs.push_back(records[i].to_json());
        return logs;
    }

    std::string logs_root_;
    long long fresh_ms_;
    std::function<long long()> now_ms_;
    std::mutex mutex_;
    std::map<std::string, std::pair<Json, long long>> cache_;
};

/** zod writes `path` before `message` for a wrong type, after it for a failed check. */
Json issue_of(const char* code, const char* key, const std::string& message, Json details, bool check = true) {
    Json issue = Json::object();
    issue["code"] = code;
    for (const auto& item : details.items()) issue[item.key()] = item.value();
    if (check) issue["message"] = message;
    issue["path"] = Json::array({key});
    issue["message"] = message;
    return issue;
}

LocalResponse query_route(const ApiRequest& request, const LogRoutesDeps& deps, std::atomic<int>& active) {
    if (Json issues = log_query_issues(request); !issues.empty()) {
        return json_response(Json{{"error", "invalid_query"}, {"issues", std::move(issues)}}, 400);
    }
    const auto from = log::parse_timestamp(*request.query_value("from"));
    const auto to = log::parse_timestamp(*request.query_value("to"));
    if (!from || !to || *from > *to) return json_response(Json{{"error", "invalid_time_range"}}, 400);
    struct Slot {
        std::atomic<int>& active;
        int before = active++;
        ~Slot() { --active; }
    } slot{active};
    if (slot.before >= kMaxQueries) return json_response(Json{{"error", "too_many_log_queries"}}, 429);
    log::LogQuery query;
    query.codes = as_set(codes_of(request));
    query.from = *from;
    query.to = *to;
    query.level = request.query_value("level");
    query.contains = request.query_value("contains").value_or("");
    query.limit = static_cast<std::size_t>(lapilli::js_math::js_to_number(request.query_value("limit").value_or("300")));
    try {
        Json logs = Json::array();
        for (const auto& line : log::query_logs(deps.logs->logs_root(), query, [&]() -> const log::DuckDbLibrary& { return deps.logs->duckdb(); })) {
            logs.push_back(line.to_json());
        }
        return json_response(Json{{"logs", std::move(logs)}});
    } catch (const std::exception& error) {
        deps.log(40, "log query failed", Json{{"err", error.what()}});
        return json_response(Json{{"error", "log_query_failed"}}, 500);
    }
}

LocalResponse invalid_body(const fields::BodyReader& body) {
    return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
}

constexpr const char* kTasks =
    "SELECT et.*, s.code AS service_code, s.name AS service_name FROM error_tasks et "
    "LEFT JOIN service_instances si ON si.id = et.service_instance_id LEFT JOIN services s ON s.id = si.service_id "
    "WHERE ?1 IS NULL OR et.state = ?1 ORDER BY et.last_seen_at DESC LIMIT 200";

db::Value value_or_null(const std::optional<std::string>& text) { return text ? db::Value{*text} : db::Value{}; }

LocalResponse change_task(const ApiRequest& request, const LogRoutesDeps& deps) {
    fields::BodyReader body(request.json_or_empty());
    const auto state = body.nullable_text("state").value;
    static const std::vector<std::string> kStates{"open", "ack", "resolved", "dismissed", "snoozed"};
    if (state && std::find(kStates.begin(), kStates.end(), *state) == kStates.end()) {
        body.field_error("state", "Invalid enum value. Expected 'open' | 'ack' | 'resolved' | 'dismissed' | 'snoozed', received '" + *state + "'");
    }
    const auto note = body.nullable_text("note").value;
    const auto snooze = body.nullable_text("snooze_until").value;
    const auto snooze_ms = snooze && !snooze->empty() ? log::parse_timestamp(*snooze) : std::nullopt;
    if (snooze && !snooze->empty() && !snooze_ms) body.field_error("snooze_until", "Invalid datetime");
    if (!body.ok()) return invalid_body(body);
    const std::int64_t now = deps.now_ms();
    // Putting a task off anew without a time does not fall back on an earlier one, which may have passed.
    const int changed = deps.database->with([&](db::Database& db) {
        return db.run("UPDATE error_tasks SET state = COALESCE(?1, state), note = COALESCE(?2, note), "
               "snooze_until = CASE WHEN ?1 = 'snoozed' THEN ?3 ELSE COALESCE(?3, snooze_until) END, "
               "triaged_by = ?4, triaged_at = ?5, updated_at = ?5 WHERE id = ?6",
               {value_or_null(state), value_or_null(note), snooze_ms ? db::Value{static_cast<std::int64_t>(*snooze_ms)} : db::Value{},
                request.actor(), now, request.param("id")});
    });
    if (changed == 0) return json_response(Json{{"error", "not_found"}}, 404);
    return json_response(Json{{"ok", true}});
}

LocalResponse add_rule(const ApiRequest& request, const LogRoutesDeps& deps) {
    fields::BodyReader body(request.json_or_empty());
    const auto name = body.text("name", {false, 1, std::nullopt});
    const auto pattern = body.text("pattern", {false, 1, std::nullopt});
    const std::string type = body.optional_text("pattern_type").value_or("regex");
    if (type != "regex" && type != "keyword") {
        body.field_error("pattern_type", "Invalid enum value. Expected 'regex' | 'keyword', received '" + type + "'");
    }
    if (pattern && type == "regex") {
        try {
            (void)log::rule_pattern(*pattern);
        } catch (const std::exception&) {
            body.field_error("pattern", "Invalid regular expression");
        }
    }
    const std::string severity = body.optional_text("severity").value_or("error");
    const auto codes = body.optional_texts("service_codes");
    if (!body.ok()) return invalid_body(body);
    const std::string id = deps.new_id();
    deps.database->with([&](db::Database& db) {
        db.run("INSERT INTO error_rules (id, name, pattern, pattern_type, severity, service_codes) VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
               {id, *name, *pattern, type, severity, codes ? db::Value{lapilli::json::stringify(Json(*codes))} : db::Value{}});
    });
    return json_response(Json{{"ok", true}, {"id", id}});
}

} // namespace

Json last_log_view(const log::LogBus& bus, const std::string& code) {
    const auto newest = bus.recent_of(code, 1);
    if (newest.empty()) return nullptr;
    Json view = Json::object();
    view["at"] = newest[0].line.ts;
    view["level"] = fields::or_null(newest[0].level);
    view["line"] = lapilli::text::js_slice(newest[0].line.line, 0, 200);
    return view;
}

Json log_query_issues(const ApiRequest& request) {
    Json issues = Json::array();
    for (const char* key : {"from", "to"}) {
        const auto value = request.query_value(key);
        if (!value) issues.push_back(issue_of("invalid_type", key, "Required", Json{{"expected", "string"}, {"received", "undefined"}}, false));
        else if (value->empty()) {
            issues.push_back(issue_of("too_small", key, "String must contain at least 1 character(s)",
                                      Json{{"minimum", 1}, {"type", "string"}, {"inclusive", true}, {"exact", false}}));
        }
    }
    if (const auto level = request.query_value("level"); level && std::find(levels().begin(), levels().end(), *level) == levels().end()) {
        std::string expected;
        for (const auto& item : levels()) expected += (expected.empty() ? "'" : " | '") + item + "'";
        Json issue = Json::object();
        issue["received"] = *level;
        issue["code"] = "invalid_enum_value";
        issue["options"] = levels();
        issue["path"] = Json::array({"level"});
        issue["message"] = "Invalid enum value. Expected " + expected + ", received '" + *level + "'";
        issues.push_back(std::move(issue));
    }
    if (const auto contains = request.query_value("contains"); contains && lapilli::text::js_length(*contains) > 1000) {
        issues.push_back(issue_of("too_big", "contains", "String must contain at most 1000 character(s)",
                                  Json{{"maximum", 1000}, {"type", "string"}, {"inclusive", true}, {"exact", false}}));
    }
    if (const auto raw = request.query_value("limit")) {
        const double limit = lapilli::js_math::js_to_number(*raw);
        if (std::isnan(limit)) {
            issues.push_back(issue_of("invalid_type", "limit", "Expected number, received nan", Json{{"expected", "number"}, {"received", "nan"}}, false));
            return issues;
        }
        if (!lapilli::js_math::js_is_integer(limit)) {
            issues.push_back(issue_of("invalid_type", "limit", "Expected integer, received float", Json{{"expected", "integer"}, {"received", "float"}}));
        }
        if (limit <= 0) {
            issues.push_back(issue_of("too_small", "limit", "Number must be greater than 0",
                                      Json{{"minimum", 0}, {"type", "number"}, {"inclusive", false}, {"exact", false}}));
        }
        if (limit > kMaxQueryLines) {
            issues.push_back(issue_of("too_big", "limit", "Number must be less than or equal to 5000",
                                      Json{{"maximum", 5000}, {"type", "number"}, {"inclusive", true}, {"exact", false}}));
        }
    }
    return issues;
}

void add_log_routes(ApiRouter& router, LogRoutesDeps deps) {
    log::LogBus& bus = deps.logs->bus();
    router.add("GET", "/api/v1/services/:code/logs", [&bus](const ApiRequest& request) {
        const std::string code = request.param("code");
        return stream_lines(bus, [code](const std::string& other) { return other == code; }, Json{{"code", code}});
    });
    router.add("GET", "/api/v1/services/:code/logs/recent", [&bus](const ApiRequest& request) {
        return lines_response(bus.recent_of(request.param("code"), limit_of(request, 200, 5000)));
    });
    router.add("GET", "/api/v1/logs", [&bus](const ApiRequest& request) {
        const auto codes = codes_of(request);
        const auto wanted = as_set(codes);
        return stream_lines(bus, [wanted](const std::string& code) { return !wanted || wanted->count(code) > 0; },
                            Json{{"codes", codes ? Json(*codes) : Json("all")}});
    });
    router.add("GET", "/api/v1/logs/recent", [&bus](const ApiRequest& request) {
        return lines_response(bus.recent(as_set(codes_of(request)), limit_of(request, 300, 5000)));
    });
    const auto llm = std::make_shared<LlmLogs>(deps.logs->logs_root(), deps.llm_cache_ms, deps.now_ms);
    router.add("GET", "/api/v1/logs/llm", [llm](const ApiRequest& request) {
        return json_response(Json{{"logs", llm->get(as_set(codes_of(request)), limit_of(request, 500, 5000))}});
    });
    const auto active = std::make_shared<std::atomic<int>>(0);
    router.add("GET", "/api/v1/logs/query", [deps, active](const ApiRequest& request) { return query_route(request, deps, *active); });
    router.add("GET", "/api/v1/error-tasks", [deps](const ApiRequest& request) {
        const std::string state = request.query_value("state").value_or("");
        Json tasks = deps.database->with(
            [&state](db::Database& db) { return db.objects(kTasks, {state.empty() ? db::Value{} : db::Value{state}}); });
        return json_response(Json{{"tasks", std::move(tasks)}});
    });
    router.add("PATCH", "/api/v1/error-tasks/:id", [deps](const ApiRequest& request) { return change_task(request, deps); });
    router.add("GET", "/api/v1/error-rules", [deps](const ApiRequest&) {
        return json_response(Json{{"rules", deps.database->with([](db::Database& db) { return db.objects("SELECT * FROM error_rules ORDER BY name ASC"); })}});
    });
    router.add("POST", "/api/v1/error-rules", [deps](const ApiRequest& request) { return add_rule(request, deps); });
}

} // namespace excubitor::backend
