// Domain: update
#include "update/ergo_watch/job.hpp"

#include "catalog/zod.hpp"
#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "update/checkout.hpp"
#include "update/ergo_watch/messages.hpp"
#include "update/ergo_watch/redact.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace excubitor::ergo_watch {
namespace {

using fields::text_or_empty;

constexpr long long kDiagnosticTail = 2000;

bool is_private_host(const Json& service) { return fields::is_true(service["ergo_watch"], "private"); }

std::optional<std::string> loopback_url(const Json& catalog, const std::string& code) {
    for (const auto& service : fields::list(catalog, "services")) {
        if (text_or_empty(service, "code") != code || fields::is_true(service, "disabled")) continue;
        const auto port = fields::number(service, "port");
        return port ? std::optional("http://127.0.0.1:" + std::to_string(static_cast<long long>(*port))) : std::nullopt;
    }
    return std::nullopt;
}

std::vector<std::string> contents_of(const Json& messages) {
    std::vector<std::string> all;
    for (const auto& message : messages) all.push_back(message["content"].get<std::string>());
    return all;
}

/** The state after a delivery: what is still owed, and what the next summary has to count. */
Json next_state(const Json& state, const DeliveryPlan& plan, const Json& outbox, const Json& concordia_outbox) {
    Json next = Json::object();
    next["outbox"] = outbox;
    next["concordia_outbox"] = concordia_outbox;
    next["schema"] = 1;
    next["last_summary_date"] = plan.summary_date ? Json(*plan.summary_date) : state["last_summary_date"];
    Json& since = next["since_summary"] = Json::object();
    since["public"] = plan.summary_date ? 0 : state["since_summary"]["public"].get<long long>() + plan.public_events;
    since["private"] = plan.summary_date ? 0 : state["since_summary"]["private"].get<long long>() + plan.private_events;
    return next;
}

} // namespace

Json parse_config(const Json& runtime_config) {
    using namespace zod;
    const auto without_shell_words = [](const Json& value) { return value.get<std::string>().find_first_of("\r\n&|<>^%!\"()") == std::string::npos; };
    const auto schema = object({
        {"ergo_pkg", with_default(refined(string({.min = 1}), without_shell_words, "ergo_pkg must not contain shell metacharacters"), "ergo_pkg")},
        {"delivery", with_default(enumeration({"concordia", "discord"}), "concordia")},
        {"revisor_service", with_default(string({.min = 1}), "revisor")},
        {"concordia_service", with_default(string({.min = 1}), "concordia")},
        {"summary_hour", with_default(number({.integer = true, .min = 0, .max = 23}), 9)},
        {"timeout_ms", with_default(number({.integer = true, .positive = true}), 600000)},
    });
    const Json* const section = fields::member(runtime_config, "ergo_watch");
    Context context;
    auto config = safe_parse(*schema, section == nullptr ? Json::object() : *section, context);
    if (!config) throw std::runtime_error("ergo_watch in the runtime config: " + context.first_issue().value_or("invalid"));
    return std::move(*config);
}

CollectedHosts collect_hosts(const Json& catalog, const std::string& ars_root) {
    CollectedHosts all;
    const auto issue = [&all](const Json& service, const char* message) {
        Json told = Json::object();
        told["service"] = service["code"];
        told["message"] = message;
        all.issues.push_back(std::move(told));
    };
    for (const auto& service : fields::list(catalog, "services")) {
        const Json* const watched = fields::member(service, "ergo_watch");
        if (watched == nullptr || *watched == false || fields::is_true(service, "disabled")) continue;
        const std::string cwd = text_or_empty(service, "cwd");
        if (cwd.empty()) {
            issue(service, "ergo_watch requires cwd");
            continue;
        }
        const auto dir = update::find_git_root(cwd, ars_root);
        if (!dir) {
            issue(service, "cwd is not inside a git checkout");
            continue;
        }
        auto host = std::find_if(all.hosts.begin(), all.hosts.end(), [&dir](const WatchHost& known) { return known.dir == *dir; });
        if (host == all.hosts.end()) host = all.hosts.insert(host, WatchHost{*dir, {}, false});
        host->service_codes.push_back(service["code"].get<std::string>());
        host->is_private = host->is_private || is_private_host(service);
    }
    std::stable_sort(all.hosts.begin(), all.hosts.end(), [](const WatchHost& a, const WatchHost& b) { return js::locale_compare(a.dir, b.dir) < 0; });
    return all;
}

std::vector<std::string> watch_args(const std::vector<WatchHost>& hosts, const Json& catalog, const Json& config, const std::string& state_dir,
                                    const std::string& out_dir) {
    std::vector<std::string> args{"watch"};
    const auto add = [&args](const char* name, const std::string& value) {
        args.emplace_back(name);
        args.push_back(value);
    };
    for (const auto& host : hosts) add("--host", host.dir);
    add("--state", state_dir);
    add("--out", out_dir);
    if (const auto url = loopback_url(catalog, text_or_empty(config, "revisor_service"))) add("--revisor-url", *url);
    if (const auto url = loopback_url(catalog, text_or_empty(config, "concordia_service"))) add("--concordia-url", *url);
    return args;
}

JobResult run_job(const JobInput& input) {
    const auto collected = collect_hosts(input.catalog, input.ars_root);
    JobResult result;
    Json& told = result.told = Json::object();
    told["ok"] = true;
    told["hosts"] = collected.hosts.size();
    told["events"] = 0;
    told["messages"] = 0;
    told["delivery"] = nullptr;
    told["run_id"] = nullptr;
    told["sent"] = 0;
    told["withheld"] = 0;
    told["unsent"] = 0;
    told["issues"] = collected.issues;
    told["error"] = nullptr;
    const auto finish = [&result, &told](const std::optional<std::string>& error) {
        result.ok = !error;
        told["ok"] = result.ok;
        told["error"] = fields::or_null(error);
        return result;
    };
    if (collected.hosts.empty()) {
        result.text = "ergo_watch の対象がありません。";
        return result;
    }

    const std::string out_dir = node_path::join(input.state_dir, "out");
    std::filesystem::create_directories(lapilli::fs::from_utf8(out_dir));
    clear_events_file(out_dir);
    const auto run = input.exec(input.config["ergo_pkg"].get<std::string>(), watch_args(collected.hosts, input.catalog, input.config, input.state_dir, out_dir),
                                input.state_dir, std::chrono::milliseconds(input.config["timeout_ms"].get<long long>()), false);
    if (!run.ok) {
        return finish("ergo_pkg watch failed (exit " + (run.code ? std::to_string(*run.code) : "null") + "): " +
                      redact_value(lapilli::text::js_slice(lapilli::text::js_trim(run.stderr_text), -kDiagnosticTail)));
    }

    const Json file = read_events_file(out_dir);
    PlanInput wanted;
    wanted.events = file["events"];
    for (const auto& host : collected.hosts) wanted.hosts.push_back({host, read_host_report(host.dir)});
    wanted.sources = file["sources"];
    wanted.state = read_delivery_state(input.state_dir);
    wanted.now_ms = input.now_ms;
    wanted.summary_hour = input.config["summary_hour"].get<int>();
    const auto plan = plan_delivery(wanted);
    told["events"] = wanted.events.size();
    told["messages"] = plan.messages.size();
    result.text = format_run_text(wanted.events.size(), contents_of(plan.messages));
    if (!input.deliver) return result;

    const bool by_discord = input.config["delivery"] == "discord";
    const Json& owed = wanted.state["outbox"];
    Sent sent;
    long long unsent = 0;
    if (by_discord) {
        Json all = owed;
        for (const auto& message : plan.messages) all.push_back(message);
        sent = deliver_to_discord(all, input.webhooks, input.fetch);
        unsent = static_cast<long long>(sent.unsent.size());
    } else {
        sent = deliver_to_concordia(queue_batches(wanted.state, input.run_id, plan.messages), *input.env, input.fetch);
        for (const auto& batch : sent.unsent) unsent += static_cast<long long>(batch["messages"].size());
        if (!plan.messages.empty() || !owed.empty()) told["run_id"] = input.run_id;
    }
    write_delivery_state(input.state_dir, next_state(wanted.state, plan, by_discord ? sent.unsent : Json::array(),
                                                     by_discord ? wanted.state["concordia_outbox"] : sent.unsent));
    told["delivery"] = input.config["delivery"];
    told["sent"] = sent.sent;
    told["withheld"] = sent.withheld;
    told["unsent"] = unsent;
    return finish(sent.error);
}

} // namespace excubitor::ergo_watch
