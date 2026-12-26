// Domain: catalog
#include "catalog/catalog_schema.hpp"

namespace excubitor::catalog {

namespace {

using namespace zod;
using Fields = std::vector<std::pair<std::string, SchemaPtr>>;

SchemaPtr str() { return string(); }
SchemaPtr opt(SchemaPtr inner) { return optional(std::move(inner)); }
SchemaPtr def(SchemaPtr inner, Json value) { return with_default(std::move(inner), std::move(value)); }
SchemaPtr num() { return number(); }
SchemaPtr integer() { return number({.integer = true}); }
SchemaPtr positive() { return number({.positive = true}); }
SchemaPtr positive_int() { return number({.integer = true, .positive = true}); }
SchemaPtr int_min(double min) { return number({.integer = true, .min = min}); }
SchemaPtr int_range(double min, double max) { return number({.integer = true, .min = min, .max = max}); }
SchemaPtr strings() { return array(str()); }
SchemaPtr string_record() { return record(str()); }

SchemaPtr health() {
    return object({
        {"type", enumeration({"http", "tcp", "cmd", "process"})},
        {"url", opt(str())},
        {"command", opt(str())},
        {"args", def(strings(), Json::array())},
        {"interval_sec", def(num(), 30)},
        {"grace_period_sec", def(num(), 10)},
    });
}

SchemaPtr log_source() {
    return union_of({
        object({{"docker", str()}}),
        object({{"file", str()}}),
        object({{"process", enumeration({"stdout", "stderr", "both"})}}),
    });
}

SchemaPtr infisical() {
    return object({
        {"project_id", str()},
        {"environment", str()},
        {"inject", def(boolean(), false)},
        {"prefix", def(str(), "")},
        {"include", opt(strings())},
        {"exclude", opt(strings())},
        {"required_env", opt(strings())},
    });
}

SchemaPtr requires_secret() { return object({{"service", str()}, {"keys", array(str(), 1)}}); }

SchemaPtr cernere_launch_credentials() {
    return object({
        {"target_project", string({.min = 1})},
        {"issuer_client_id_env", def(str(), "EXCUBITOR_CERNERE_CLIENT_ID")},
        {"issuer_client_secret_env", def(str(), "EXCUBITOR_CERNERE_CLIENT_SECRET")},
    });
}

SchemaPtr auto_fix() {
    return object({
        {"enabled", def(boolean(), false)},
        {"agent", def(enumeration({"claude-code"}), "claude-code")},
        {"max_auto_attempts", def(positive_int(), 3)},
        {"working_dir", opt(str())},
        {"branch_prefix", def(str(), "excubitor/auto-fix/")},
        {"create_pr", def(boolean(), true)},
        {"pr_draft", def(boolean(), true)},
        {"prompt_extra", opt(str())},
    });
}

SchemaPtr memory_monitor_service() {
    return object({
        {"enabled", def(boolean(), true)},
        {"metrics_url", opt(str())},
        {"rss_budget_mb", opt(positive())},
        {"cpu_budget_pct", opt(positive())},
        {"leak_window_min", def(positive(), 60)},
        {"leak_threshold_mb_per_hr", def(positive(), 50)},
        {"cpu_threshold_pct", opt(positive())},
        {"cpu_window_min", opt(positive())},
    });
}

SchemaPtr managed_port() {
    return object({{"role", def(str(), "service")}, {"port", integer()}, {"env", opt(str())}});
}

SchemaPtr project_version() {
    return object({{"major", number({.integer = true, .nonnegative = true})},
                   {"minor", number({.integer = true, .nonnegative = true})}});
}

SchemaPtr android_app() {
    return object(
        {
            {"adb", string({.min = 1})},
            {"serial", string({.min = 1, .max = 128, .pattern = "^[A-Za-z0-9._:-]+$"})},
            {"apk", string({.min = 1})},
            {"package", string({.pattern = R"(^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$)"})},
            {"activity", string({.pattern = R"(^\.?[A-Za-z][A-Za-z0-9_.$]*$)"})},
        },
        true);
}

SchemaPtr viewer() {
    return object({
        {"enabled", def(boolean(), false)},
        {"loopback_required", def(boolean(), false)},
        {"entry_path", def(string({.pattern = R"(^\/(?!\/))"}), "/")},
    });
}

SchemaPtr build_service() {
    return object({
        {"code", str()},
        {"name", str()},
        {"disabled", def(boolean(), false)},
        {"description", opt(str())},
        {"tier", opt(enumeration({"saas", "infra", "personal", "local-app"}))},
        {"project_code", opt(str())},
        {"develop_derived", def(boolean(), false)},
        {"develop_from", opt(str())},
        {"component", opt(str())},
        {"port", opt(integer())},
        {"frontend_port", opt(integer())},
        {"backend_port", opt(integer())},
        {"ports", opt(array(managed_port()))},
        {"tailscale_serve", opt(boolean())},
        {"frontend_url", opt(str())},
        {"viewer", opt(viewer())},
        {"subdomain", opt(str())},
        {"domain", opt(str())},
        {"monitor_only", def(boolean(), false)},
        {"repo", opt(str())},
        {"runtime", enumeration({"docker-compose", "docker", "node", "python", "dev-process-md", "app", "native", "android"})},
        {"android", opt(android_app())},
        {"cwd", opt(str())},
        {"command", opt(str())},
        {"start_script", opt(str())},
        {"compose_file", opt(str())},
        {"services", opt(strings())},
        {"depends_on", def(strings(), Json::array())},
        {"container_names", opt(strings())},
        {"watch", opt(object({{"always_on", opt(boolean())}, {"importance", opt(enumeration({"high", "normal", "low"}))}}))},
        {"autostart", def(boolean(), false)},
        {"allow_hot_reload", def(boolean(), false)},
        {"restart_policy", def(enumeration({"no", "on-failure", "always"}), "no")},
        {"max_restart", def(num(), 5)},
        {"deploy_notify", opt(boolean())},
        {"health", opt(health())},
        {"log_sources", opt(array(log_source()))},
        {"log_path", opt(str())},
        {"infisical", opt(infisical())},
        {"requires_secret", opt(array(requires_secret()))},
        {"cernere_launch_credentials", opt(cernere_launch_credentials())},
        {"provides", opt(string_record())},
        {"env", opt(string_record())},
        {"required_env", def(strings(), Json::array())},
        {"exec", opt(str())},
        {"exec_args", opt(strings())},
        {"app_kind", opt(enumeration({"tauri", "electron", "native", "cli"}))},
        {"uses_corpus", opt(boolean())},
        {"vault_cache_fallback", opt(boolean())},
        {"ergo_watch", opt(union_of({boolean(), object({{"private", def(boolean(), false)}})}))},
        {"build_command", opt(str())},
        {"process_match", opt(str())},
        {"auto_fix", opt(auto_fix())},
        {"memory", opt(memory_monitor_service())},
    });
}

SchemaPtr memory_global() {
    SchemaPtr wsl = object({
        {"enabled", def(boolean(), true)},
        {"distros", def(strings(), Json::array())},
        {"leak_window_min", def(positive(), 120)},
        {"leak_threshold_mb_per_hr", def(positive(), 200)},
    });
    SchemaPtr cpu_alert = object({
        {"enabled", def(boolean(), true)},
        {"threshold_pct", def(positive(), 85)},
        {"window_min", def(positive(), 15)},
        {"sustained_ratio", def(number({.min = 0, .max = 1}), 0.8)},
        {"min_samples", def(positive(), 8)},
    });
    SchemaPtr pct = number({.positive = true, .max = 100});
    SchemaPtr resource_alert = object({
        {"enabled", def(boolean(), true)},
        {"disk_paths", def(strings(), Json::array())},
        {"disk_free_warn_pct", def(pct, 10)},
        {"disk_free_critical_pct", def(pct, 5)},
        {"memory_warn_pct", def(pct, 90)},
        {"memory_critical_pct", def(pct, 97)},
        {"memory_window_min", def(positive(), 10)},
    });
    return object({
        {"resource_alert", def(resource_alert, Json::object())},
        {"enabled", def(boolean(), true)},
        {"interval_sec", def(positive(), 60)},
        {"retention_hours", def(positive(), 48)},
        {"default_service_rss_budget_mb", def(positive(), 1024)},
        {"default_service_cpu_budget_pct", def(positive(), 80)},
        {"wsl", def(wsl, Json::object())},
        {"cpu_alert", def(cpu_alert, Json::object())},
    });
}

SchemaPtr retention() {
    return object({
        {"enabled", def(boolean(), true)},
        {"logs_hours", def(positive(), 72)},
        {"liveness_hours", def(positive(), 168)},
        {"parquet_days", def(positive_int(), 90)},
        {"interval_min", def(positive(), 60)},
        {"batch_rows", def(positive_int(), 50000)},
    });
}

SchemaPtr log_store() {
    return object({
        {"ring_lines_per_service", def(positive_int(), 2000)},
        {"ring_lines_global", def(positive_int(), 20000)},
        {"compact_hour_utc", def(int_range(0, 23), 18)},
    });
}

SchemaPtr monitor() {
    return object({
        {"health_interval_sec", def(int_min(10), 60)},
        {"inventory_interval_sec", def(int_min(60), 300)},
        {"probe_concurrency", def(positive_int(), 8)},
        {"liveness_heartbeat_sec", def(positive_int(), 300)},
    });
}

SchemaPtr federation() {
    return object({
        {"peer_poll_sec", def(int_min(10), 60)},
        {"peer_timeout_ms", def(positive_int(), 5000)},
        {"stale_after_sec", def(positive_int(), 180)},
        {"peer_down_after_sec", def(positive_int(), 300)},
    });
}

SchemaPtr netwatch() {
    SchemaPtr overlay = object({
        {"file", def(str(), "data/netwatch/overlay.telalist")},
        {"max_rows", def(int_range(1, 256), 12)},
        {"include", def(enumeration({"foreign", "public"}), "public")},
        {"interval_sec", def(int_min(1), 2)},
    });
    SchemaPtr detect = object({
        {"owner_poll_sec", def(int_range(0, 60), 2)},
        {"allowed_ports", def(array(int_range(1, 65535)), Json::array({53, 80, 443, 853}))},
        {"trusted_domains", def(array(string({.min = 1})), Json::array())},
    });
    SchemaPtr block = object({
        {"enabled", def(boolean(), true)},
        {"file", def(string({.min = 1}), "data/netwatch/firewall-blocks.json")},
        {"status_file", def(str(), "")},
        {"max_entries", def(int_range(1, 1000), 256)},
        {"default_ttl_min", def(int_min(1), 60)},
        {"max_ttl_min", def(int_min(1), 10080)},
        {"protected_addresses", def(array(string({.min = 1})), Json::array())},
        {"protected_programs", def(array(string({.min = 1})), Json::array())},
    });
    return object({
        {"enabled", def(boolean(), true)},
        {"capture_filter", def(str(), "")},
        {"name_resolution", def(str(), "g")},
        {"home_country", def(string({.pattern = "^[A-Za-z]{2}$", .to_upper = true}), "JP")},
        {"max_destinations", def(int_range(16, 100000), 5000)},
        {"dns_ttl_sec", def(int_min(60), 3600)},
        {"restart_after_min", def(int_min(0), 60)},
        {"retry_after_sec", def(int_min(5), 30)},
        {"overlay", def(overlay, Json::object())},
        {"detect", def(detect, Json::object())},
        {"block", def(block, Json::object())},
    });
}

SchemaPtr dns_filter() {
    return object({
        {"enabled", def(boolean(), true)},
        {"rules_file", def(string({.min = 1}), "data/dnsfilter/rules.json")},
        {"max_rules", def(int_range(1, 10000), 1000)},
        {"max_ttl_min", def(int_min(1), 525600)},
        {"block_doh", def(boolean(), true)},
        {"blocked_domains", def(array(string({.min = 1})), Json::array())},
        {"allowed_domains", def(array(string({.min = 1})), Json::array())},
        {"allowed_clients", def(array(string({.min = 1})), Json::array())},
        {"upstream_timeout_ms", def(int_range(200, 10000), 3000)},
        {"max_in_flight", def(int_range(1, 10000), 256)},
        {"query_log_size", def(int_range(10, 20000), 1000)},
    });
}

SchemaPtr build_catalog() {
    return object({
        {"project_versions", def(record(project_version()), Json::object())},
        {"services", array(unknown())},
        {"global", opt(object({{"env", opt(string_record())}}))},
        {"memory_monitor", def(memory_global(), Json::object())},
        {"docker", def(object({{"host", opt(str())}}), Json::object())},
        {"retention", def(retention(), Json::object())},
        {"log_store", def(log_store(), Json::object())},
        {"monitor", def(monitor(), Json::object())},
        {"federation", def(federation(), Json::object())},
        {"netwatch", def(netwatch(), Json::object())},
        {"dns_filter", def(dns_filter(), Json::object())},
    });
}

} // namespace

const zod::Schema& service_schema() {
    static const zod::SchemaPtr schema = build_service();
    return *schema;
}

const zod::Schema& catalog_schema() {
    static const zod::SchemaPtr schema = build_catalog();
    return *schema;
}

} // namespace excubitor::catalog
