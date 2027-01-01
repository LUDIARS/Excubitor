// Domain: http-api
// Supervisor-owned native backend and isolated read-only diagnostics.
#ifdef EXCUBITOR_SUPERVISED_HANDOVER_TEST
#include "backend/supervised_handover.hpp"
#endif
#ifdef EXCUBITOR_WRITER_HANDOVER_TEST
#include "backend/isolated_handover.hpp"
#endif
#ifdef EXCUBITOR_ISOLATED_PORT_READS
#include "backend/isolated_capture.hpp"
#endif
#include "backend/memory_summary.hpp"
#ifdef EXCUBITOR_COLLECTION_FIXTURE
#include "collection_fixture.hpp"
#endif
#ifndef EXCUBITOR_COLLECTION_FIXTURE
#include "chain/service_entrance.hpp"
#endif
#include "backend/access_http.hpp"
#include "secrets/config_store.hpp"
#include "backend/health_cache.hpp"
#ifndef EXCUBITOR_COLLECTION_FIXTURE
#include "backend/full_backend.hpp"
#endif
#include "backend/overview_cache.hpp"
#include "backend/local_overview.hpp"
#include "backend/http_relay.hpp"
#include "backend/native_owned.hpp"
#include "backend/observation_owner.hpp"

#include "backend/browser_guard.hpp"
#include "backend/service_list.hpp"
#include "backend/native_local.hpp"
#include "backend/preflight_route.hpp"
#include "backend/local_inventory.hpp"
#include "backend/local_backup.hpp"
#include "backend/backup_prune.hpp"
#include "backend/local_queue.hpp"
#include "backend/local_registry.hpp"
#include "backend/job_replay.hpp"
#include "backend/run_history.hpp"
#include "backend/task_action.hpp"
#include "backend/job_journal_read.hpp"
#include "backend/release_detail.hpp"
#include "common/service_port.hpp"
#include "backend/local_colab.hpp"
#include "backend/web_ui.hpp"
#ifdef __linux__
#include "backend/settings_ui.hpp"
#include "backend/owner_receiver.hpp"
#include "mcp/restricted.hpp"
#endif
#include "local_control/daily.hpp"
#include "local_control/log_view.hpp"
#include "mcp/local_http.hpp"
#include "process/listeners.hpp"
#include "backend/retention_loop.hpp"
#include "catalog/root_catalog.hpp"
#include "common/env.hpp"
#include "process/process_log.hpp"
#include "secrets/master_key.hpp"
#include "secrets/settings_entrance.hpp"
#include "db/excubitor_schema.hpp"
#include "db/retention.hpp"
#include "db/sqlite.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>
#include <lapilli/process.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace {

namespace be = excubitor::backend;
using lapilli::Json;

std::atomic<bool> g_stopping{false};


long long current_pid() {
#ifdef _WIN32
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

void request_stop() {
    g_stopping = true;

}

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD event) {
    switch (event) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            request_stop();
            return TRUE;
        default:
            return FALSE;
    }
}
#else
void on_signal(int) { request_stop(); }
#endif

/** One pino-shaped line on stdout (data/process-logs/excubitor.out.log under the supervisor). */
void log_named(const std::string& name, int level, const std::string& message, const Json& fields) {
    Json line = Json::object();
    line["level"] = level;
    line["time"] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    line["name"] = name;
    line["pid"] = current_pid();
    for (auto it = fields.begin(); it != fields.end(); ++it) line[it.key()] = it.value();
    line["msg"] = message;
    const std::string text = lapilli::json::stringify(line) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

void log_line(int level, const std::string& message, Json fields = Json::object()) { log_named("excubitor.backend", level, message, fields); }

void apply_boot_schema(const std::string& path,bool create) {
    excubitor::db::Database database(path,create);
    excubitor::db::ensure_excubitor_schema(database);
}

struct Args {
    bool isolated_ports = false;
    bool read_only = false;
    bool service = false;
    bool safe = false;
    bool no_logs = false;

};

[[maybe_unused]] bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--read-only") args.read_only = true;
#ifdef EXCUBITOR_ISOLATED_PORT_READS
        else if (arg == "--isolated-ports") args.isolated_ports = true;
#endif
        else if (arg == "--service") args.service = true;
        else if (arg == "--safe") args.safe = true;
        else if (arg == "--no-logs") args.no_logs = true;

        else {
            std::fprintf(stderr, "[excubitor-backend] unknown argument: %s\n", arg.c_str());
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
#ifdef EXCUBITOR_SUPERVISED_HANDOVER_TEST
    if (argc==2 && std::string_view(argv[1])=="--isolated-supervised-handover") {
        if (excubitor::env::get("EXCUBITOR_LIFECYCLE_OWNER") || excubitor::env::get("EXCUBITOR_SERVICE_MODE")) return 2;
        try { return excubitor::handover_lab::receive_exit(apply_boot_schema); }
        catch (...) { return 3; }
    }
#endif
#ifdef EXCUBITOR_WRITER_HANDOVER_TEST
    if (argc==2 && std::string_view(argv[1])=="--isolated-writer-handover") {
        if (excubitor::env::get("EXCUBITOR_LIFECYCLE_OWNER") ||
            excubitor::env::get("EXCUBITOR_SERVICE_MODE")) return 2;
        try { return be::isolated_handover(apply_boot_schema); }
        catch (...) { return 4; }
    }
#endif
    Args args;
#ifdef EXCUBITOR_COLLECTION_FIXTURE
    if (argc!=2) return 2;
    const auto owner = excubitor::env::get("EXCUBITOR_LIFECYCLE_OWNER");
    const bool observe = std::string(argv[1])=="--fixture-local-health";
    const bool replay = std::string(argv[1])=="--fixture-peers";
    const bool supervised = std::string(argv[1])=="--fixture-supervised";
    const auto fixture_token = excubitor::env::get("EXCUBITOR_INSTANCE_TOKEN");
    if (supervised) {
        if (owner!="fixture-supervisor" || !fixture_token || fixture_token->empty()) return 2;
    } else if ((!replay && !observe && std::string(argv[1])!="--fixture-collect") || owner=="supervisor" || owner=="fixture-supervisor") return 2;
    args.read_only = true; // HTTP surface stays restricted to diagnostic reads.
#else
    if (!parse_args(argc, argv, args)) return 2;
#endif
    const std::string root = lapilli::fs::to_utf8(std::filesystem::current_path());

    int port = 0;
    try {
        port = excubitor::required_service_port(excubitor::env::get("EXCUBITOR_PORT"));
    } catch (const std::exception& error) {
        log_line(50, error.what());
        return 1;
    }
#ifdef EXCUBITOR_ISOLATED_PORT_READS
    if (args.isolated_ports && (!args.read_only || port == EXCUBITOR_OWNER_DENY_PORT || !be::loopback_only())) return 2;
#endif
    const bool standalone = !args.read_only;
#if defined(__linux__) || !defined(EXCUBITOR_COLLECTION_FIXTURE)
    const bool restricted_mode = excubitor::env::get("EXCUBITOR_RESTRICTED").value_or("0") != "0";
#endif
    if (standalone && (!args.service || args.read_only ||
        excubitor::env::get("EXCUBITOR_LIFECYCLE_OWNER") != "supervisor" ||
        excubitor::env::get("EXCUBITOR_SERVICE_MODE") != "1" ||
        excubitor::env::get("EXCUBITOR_INSTANCE_TOKEN").value_or("").empty() ||
        !excubitor::env::get("EXCUBITOR_ADMIN_ALLOWED_ORIGINS").value_or("").empty())) {
        log_line(50, "service requires local supervisor ownership without public delegation");
        return 2;
    }
    if (args.read_only) {
        if (args.service || excubitor::env::get("EXCUBITOR_SERVICE_MODE") == "1") return 2;
        args.safe = args.no_logs = true;
    }

#ifdef EXCUBITOR_COLLECTION_FIXTURE
    if (port==EXCUBITOR_OWNER_DENY_PORT) return 2;
    std::optional<excubitor::test::CollectionFixture> fixture;
    try {
        fixture.emplace(root,supervised);
        if (observe) fixture->enable_local_health(excubitor::env::get("EXCUBITOR_FIXTURE_HEALTH_PORT").value_or(""),port);
    } catch (...) {
        log_line(50, "Isolated observation store unavailable");
        return 1;
    }
#else
    std::optional<be::BackendLease> lease;
    try {
        lease.emplace(root);
    } catch (const std::exception&) {
        log_line(50, "backend data lease unavailable");
        return 1;
    }
#endif
    const auto boot = be::boot_info(excubitor::env::process_reader(), args.service, args.safe, args.no_logs,
                                    excubitor::secrets::host_name());

    auto identity = args.read_only ? std::nullopt : excubitor::env::get("EXCUBITOR_INSTANCE_TOKEN");
#ifdef EXCUBITOR_COLLECTION_FIXTURE
    if (supervised) identity = fixture_token;
    std::atomic<bool> collected{false};
#endif
    be::HealthCache health(current_pid(), identity, boot,
                           excubitor::process::iso_now());


    const auto origins = args.read_only ? std::nullopt : excubitor::env::get("EXCUBITOR_ADMIN_ALLOWED_ORIGINS");
    const auto data_dir = std::filesystem::path(lapilli::fs::from_utf8(root)) / "data";
#ifdef EXCUBITOR_COLLECTION_FIXTURE
    const auto& db_path = fixture->writer.path();
#else
    const auto db_path = lapilli::fs::to_utf8(data_dir / "excubitor.sqlite");
#endif
    auto summary = std::make_shared<be::MemorySummary>();
    auto overview = std::make_shared<be::OverviewCache>();
    be::LocalOverview local_overview;
    std::shared_ptr<excubitor::process::PortReportCache> ports;
    const auto ticks = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    Json declarations;
    if (standalone) ports = std::make_shared<excubitor::process::PortReportCache>(ticks, 1000);
#ifdef EXCUBITOR_ISOLATED_PORT_READS
    if (args.isolated_ports) ports = std::make_shared<excubitor::process::PortReportCache>(ticks);
#endif
    Json native_services;
    std::atomic<std::shared_ptr<const Json>> control_catalog{};
    using Inventory=excubitor::catalog::LoadedCatalog;
    std::atomic<std::shared_ptr<const Inventory>> inventory{};
#ifdef __linux__
    be::local_registry::Sweep sweep;
#endif
    auto publish_inventory = [&](const Inventory& loaded) {
        if (!standalone) return;
        auto old=inventory.load();
        if (!loaded.warnings.empty()) inventory.store(nullptr);
        else if (!old || old->catalog!=loaded.catalog) inventory.store(std::make_shared<const Inventory>(loaded));
    };
    auto publish_catalog = [&](const Json& next) {
        if (standalone) {
            native_services = next.at("services");
            control_catalog.store(std::make_shared<const Json>(next));
        }
#ifdef EXCUBITOR_ISOLATED_PORT_READS
        if (ports) declarations = next.at("services");
#endif
        summary->publish(next);
        local_overview.configure(next);
        overview->clear();
    };
    excubitor::catalog::FragmentCache fragment_cache;
    try {
        if (args.read_only) {
#ifdef EXCUBITOR_COLLECTION_FIXTURE
            if (replay) publish_catalog(fixture->catalog);
            else summary->publish(fixture->catalog);
#else
            // Do not read a master key, config.enc, extra discovery roots or
            // administrator overrides in standalone diagnostics.
            struct EmptyEnv final : excubitor::env::Reader {
                std::optional<std::string> get(std::string_view) const override { return std::nullopt; }
            } empty;
            excubitor::catalog::FragmentContext local;
            local.env = &empty;
            local.cwd = local.ars_root = root;
            publish_catalog(excubitor::catalog::load_catalog(local,"excubitor.config.yaml").catalog);
#endif
        } else {
            const auto loaded=excubitor::catalog::load_root_catalog(
                excubitor::env::process_reader(),root,&fragment_cache);
            publish_catalog(loaded.catalog);
            publish_inventory(loaded);
        }
    } catch (...) {
        log_line(40, "Memory summary catalog unavailable");
        if (standalone) return 1;
#ifdef EXCUBITOR_COLLECTION_FIXTURE
        return 1;
#endif
    }
    std::string status_endpoint;
    std::shared_ptr<const be::MonitorReads> monitors;
#ifdef EXCUBITOR_COLLECTION_FIXTURE
    if (supervised) {
        monitors = fixture->monitor_reads();
        const auto dir = lapilli::fs::from_utf8(root);
        if (std::filesystem::is_regular_file(std::filesystem::symlink_status(dir/"status-read.fixture")))
            status_endpoint = lapilli::fs::to_utf8(dir/"test.sock");
    }
#endif
    auto options = be::backend_routes(health, origins && !origins->empty(), db_path, args.read_only,
                                      summary, overview, ports, monitors, status_endpoint);
    if (origins && !origins->empty()) {
        options.access_guard = be::public_access_guard(*origins, [] {
            const auto& env = excubitor::env::process_reader();
            excubitor::secrets::MasterKeys keys(env);
            excubitor::secrets::ConfigStore store(env, keys);
            return store.service_runtime_config("excubitor").value_or(Json::object());
        });
    }
#ifdef EXCUBITOR_COLLECTION_FIXTURE
    if (supervised) {
        options.local = [route=std::move(options.local),&collected](const be::LocalRequest& request) {
            auto result = route(request);
            if (request.path=="/health" && result && result->status==200) {
                auto body = lapilli::json::parse(result->body);
                body["collection_ready"] = collected.load();
                result->body = lapilli::json::stringify(body);
            }
            return result;
        };
    }
#endif
    if (standalone) {


        options.isolated_control = [ports,&control_catalog](const be::LocalRequest& r,
                std::string_view body, std::optional<std::string> actor) {
            auto declared=control_catalog.load();
            if (!declared) return be::local_error(503,"catalog_unavailable");
            return be::native_control(r,body,actor,*ports,*declared);
        };
        auto preflight_busy = std::make_shared<std::atomic<bool>>(false);
        options.local = [route=std::move(options.local),ports,db_path,root,preflight_busy,&inventory
#ifdef __linux__
            ,&sweep,safe=args.safe
#endif
            ](const be::LocalRequest& r)
                -> std::optional<be::LocalResponse> {
            // src/aws-compute/router.ts and security/local-http.ts require the
            // real loopback peer AND the local browser policy. No delegated access.
            constexpr std::string_view jobs="/api/v1/aws-compute/jobs";
#ifdef __linux__
            if ((r.method=="GET" && (r.path==be::local_registry::path || r.path==be::local_registry::orphans)) ||
                ((r.method=="DELETE" || r.method=="PUT") && r.path.starts_with("/api/v1/aws-compute/targets/")))
                return be::local_registry::serve(r,db_path,root,inventory.load()!=nullptr,&sweep);
            if (r.method=="POST" && r.path==jobs) {
                const auto generation=inventory.load();
                auto answer=be::local_queue::replay(r,db_path,root,!safe && generation && !g_stopping);
                if (g_stopping || generation!=inventory.load()) return be::local_error(503,"queue_unavailable");
                return answer;
            }
            if (r.method=="POST" && r.path.starts_with("/api/v1/aws-compute/jobs/") && r.path.ends_with("/cancel"))
                return be::local_queue::cancel(r,db_path,inventory.load()!=nullptr);
#endif
            if (r.method=="GET" && (r.path==jobs || r.path.starts_with("/api/v1/aws-compute/jobs/"))) {
                if (auto denied=be::browser_rejection(be::browser_gate(r,false))) return denied;
                if (!r.verified_loopback || r.proxied || r.ambiguous || r.has_body || !r.target.starts_with(jobs))
                    return be::local_error(403,"loopback_required");
                std::string_view suffix(r.target);
                suffix.remove_prefix(jobs.size());
                if (suffix.starts_with('/')) suffix=suffix.substr(0,suffix.find('?'));
                const auto result=excubitor::journal::read_jobs(db_path,suffix);
                return be::LocalResponse{result.status,"application/json",lapilli::json::stringify(result.body)};
            }
            if (r.proxied || r.ambiguous) return be::local_error(403,"denied");
            if (auto denied=be::browser_rejection(be::browser_gate(r,false))) return denied;
            if (r.method=="GET" && r.path=="/api/v1/auto-fix/runs") {
                if (!r.verified_loopback || r.has_body) return be::local_error(403,"forbidden");
                auto generation=inventory.load();
                if (!generation) return be::local_error(503,"history_unavailable");
                auto reply=be::run_history(r,db_path,generation->catalog);
                if (inventory.load()!=generation) return be::local_error(503,"history_unavailable");
                return reply;
            }
#ifdef __linux__
            if (be::colab_cancel_path(r) || (r.method=="GET" && r.path=="/api/v1/colab/site") ||
                (r.method=="POST" && r.path=="/api/v1/colab/site/readiness")) {
                const auto generation=inventory.load();
                if (!generation) return be::local_error(503,"colab_unavailable");
                auto reply=be::local_colab(r,db_path);
                if (generation!=inventory.load()) return be::local_error(503,"colab_unavailable");
                return reply;
            }
            if(r.method=="POST" && r.path.starts_with(be::local_inventory::restore_prefix) && r.path.ends_with("/step"))
                return be::local_inventory::mark_step(r,root,db_path,inventory.load()!=nullptr);
            if (r.method=="GET" && (r.path=="/api/v1/test-clusters" || r.path=="/api/v1/garnet-app" ||
                                    r.path=="/api/v1/local-postgres" || r.path=="/api/v1/pg-backup")) {
                if (!r.verified_loopback || r.has_body) return be::local_error(403,"forbidden");
                const auto generation=inventory.load();
                if (generation) {
                    try {
                        auto data=r.path=="/api/v1/pg-backup" ? be::local_inventory::backup(root,*generation,db_path)
                            : be::local_inventory::project(root,r.path,*generation);
                        if (data && generation==inventory.load())
                            return be::LocalResponse{200,"application/json",lapilli::json::stringify(*data)};
                    } catch (const std::exception&) { /* do not expose filesystem errors */ }
                }
                return be::local_error(503,"inventory_unavailable");
            }
#endif
            if (r.method=="GET" && r.path==be::kPreflightPath)
                return be::serve_preflight(r,*preflight_busy,[&root](const excubitor::preflight::Request& request) {
                    return excubitor::preflight::run(request,excubitor::preflight::process_context(root,"backend"));
                });
            if (r.path=="/mcp" && (r.method=="GET" || r.method=="DELETE")) {
                if (!r.verified_loopback) return be::local_error(403,"forbidden");
                const auto result=excubitor::mcp::method_not_allowed();
                return be::LocalResponse{result.status,result.type,result.body};
            }
            if (r.method=="GET" && r.path.starts_with(excubitor::release_list::detail_prefix))
                return excubitor::release_list::detail(r,root);
            if (r.method=="GET" && r.path=="/api/v1/releases") {
                if (!r.verified_loopback || r.has_body) return be::local_error(403,"forbidden");
                try {
                    return be::LocalResponse{200,"application/json",
                        lapilli::json::stringify(excubitor::release_list::read(root))};
                } catch (...) { return be::local_error(503,"manifest_unavailable"); }
            }
            if (r.path=="/api/v1/services" || r.path=="/api/v1/ports") {
                if (r.proxied || r.has_body || be::browser_gate(r,false)!=be::BrowserGate::local)
                    return be::LocalResponse{403,"application/json",R"({"error":"forbidden"})"};
                if (r.method=="GET" || r.method=="HEAD") return be::observed_list(*ports,r.target);
            }
            auto result = route(r);
            if (r.path=="/health" && result && result->status==200) {
                auto body=lapilli::json::parse(result->body);
                const auto snapshot=ports->view().fresh();
                body["native_ready"]=snapshot && snapshot->service_list().has_value();


                result->body=lapilli::json::stringify(body);
            }
            return result;
        };
    }
    std::atomic<std::shared_ptr<const Inventory>> published_reads{inventory.load()};
    if (standalone) {
#ifndef EXCUBITOR_COLLECTION_FIXTURE
        if (!args.safe && lease && identity && !identity->empty()) {
            excubitor::mcp::attach_local_reads(options,[&]() -> std::shared_ptr<const void> {
                if (g_stopping) return {};
                const auto ready=published_reads.load();
                return ready==inventory.load()?ready:nullptr;
            });
        }
#endif
        be::ui::ScheduleWriter writer;
        if (!args.safe && identity && !identity->empty()) {
            writer=[generation=*identity](std::string_view body) {
                const int status=excubitor::local_control::save_schedule(generation,body);
                return be::LocalResponse{status,"application/json","{}"};
            };
        }
        be::ui::LogReader log_reader;
#ifdef __linux__
        if (!boot.log_safe && !args.safe && identity && !identity->empty()) {
            log_reader=[&inventory,generation=*identity](const std::string& code)->std::optional<Json> {
                const auto loaded=inventory.load();
                if (!loaded || !excubitor::local_control::log_code(code)) return {};
                int seen=0;
                for (const auto& s:loaded->catalog.at("services")) {
                    if (s.at("code")!=code) continue;
                    if (!excubitor::local_control::visible_process(s,code)) return {};
                    ++seen;
                }
                if (seen!=1) return {};
                auto data=excubitor::local_control::process_labels(generation,code);
                if (loaded!=inventory.load()) return {};
                return data;
            };
        }
#endif
#if defined(__linux__) && !defined(EXCUBITOR_COLLECTION_FIXTURE)
        if (!args.safe && lease && identity && !identity->empty() && !options.access_guard &&
            options.host=="127.0.0.1" && be::local_queue::isolated(db_path)) {
            options.local=[api=std::move(options.local),&published_reads,&inventory,db_path]
                (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
                if (!be::task_action::matches(r)) return api(r);
                const auto generation=published_reads.load();
                auto current=[&] {return generation && !g_stopping && generation==inventory.load() &&
                    generation==published_reads.load() && be::local_queue::isolated(db_path);};
                auto reply=be::local_error(503,"task_unavailable");
                if (current()) {
                    reply=be::task_action::check(r,db_path,generation->catalog);
                    if (!current()) reply=be::local_error(503,"task_unavailable");
                }
                log_line(40,"task action not started",Json{
                    {"operation",r.path.ends_with("/auto-fix")?"auto-fix":"investigate"},{"status",reply.status}});
                return reply;
            };
        }
#endif
        be::ui::CheckBackup check_backup;
#if defined(__linux__) && !defined(EXCUBITOR_COLLECTION_FIXTURE)
        if (!args.safe && lease && identity && !identity->empty() && be::local_queue::isolated(db_path) &&
            excubitor::env::get("EXCUBITOR_ISOLATED_BACKUP_METADATA")) {
            options.local=[api=std::move(options.local),&published_reads,&inventory,root,db_path]
                (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
                if (r.method!="POST" || r.path!="/api/v1/pg-backup/prune") return api(r);
                const auto generation=published_reads.load();
                auto current=[&] {return generation && !g_stopping && generation==inventory.load() &&
                    generation==published_reads.load();};
                auto reply=current()?be::local_inventory::prune_empty(r,root,db_path,*generation,current)
                                    :be::local_error(503,"prune_unavailable");
                log_line(reply.status==200?30:40,reply.status==200?"pg-backup operation finished":"pg-backup operation failed",
                         Json{{"operation","prune"},{"status",reply.status}});
                return reply;
            };
            check_backup=[&](std::string_view target)->std::optional<excubitor::backup_selection::Inspection> {
                auto current=published_reads.load();
                if (!current || current!=inventory.load() || g_stopping) return {};
                auto checked=be::local_inventory::preflight(root,*current,db_path,target);
                if (g_stopping || current!=inventory.load() || current!=published_reads.load()) return {};
                return checked;
            };
        }
#endif
#if defined(__linux__) && !defined(EXCUBITOR_COLLECTION_FIXTURE)
        if (!args.safe && lease && identity && !identity->empty() && !options.access_guard &&
            options.host=="127.0.0.1" &&
            excubitor::secrets::settings_entrance(excubitor::env::process_reader())==excubitor::secrets::SettingsEntrance::signed_in)
            options.settings=be::ui::settings_route;
#endif
        be::ui::attach(options,std::move(writer),std::move(log_reader),std::move(check_backup));
    }
#ifdef __linux__
    if (restricted_mode) {
        const auto restricted=excubitor::env::get("EXCUBITOR_RESTRICTED");
        if (*restricted!="1" || !identity || !excubitor::mcp::restricted::install(options,*identity)) return 2;
    }
#endif
#ifndef EXCUBITOR_COLLECTION_FIXTURE
    // Everything the scoped handlers above leave: the features' routes and the built page.
    std::unique_ptr<be::FullBackend> full;
    if (standalone && !restricted_mode) {
        // Made below, once the database has its tables; no request comes in before.
        options.routes = [&full](const be::HttpRequest& request) { return full->answer(request); };
        options.routes_take = [&full](const std::string& method, const std::string& path) { return full->takes(method, path); };
        // The built page has "/"; the plain one is at "/ui/" too.
        options.local = [plain = std::move(options.local)](const be::LocalRequest& r) -> std::optional<be::LocalResponse> {
            if (r.path != "/ui/") return plain(r);
            be::LocalRequest front = r;
            front.path = "/";
            front.target.replace(0, r.path.size(), "/");
            return plain(front);
        };
    }
#endif
    options.port = static_cast<std::uint16_t>(port);
    be::RelayServer relay(options);
    try {
        relay.listen();
    } catch (const std::exception& error) {
        log_line(50, "Excubitor server listen error", Json{{"err", error.what()}, {"port", port}});
        return 1;
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif

    if (args.read_only) {
        // No Node, migrations, catalog watcher or supervisor readiness.
        // Ownership is retained through relay shutdown.
        relay.start();
#ifdef EXCUBITOR_COLLECTION_FIXTURE
        log_line(30, "Isolated observation fixture listening");
#else
        log_line(30, "Read-only diagnostics listening", Json{{"port", port}});
#endif
#ifdef EXCUBITOR_ISOLATED_PORT_READS
        auto next_attempt = ticks();
#endif
        auto next_overview = std::chrono::steady_clock::time_point{};
        while (!g_stopping) {
#ifdef EXCUBITOR_ISOLATED_PORT_READS
            if (ports && ticks() >= next_attempt) {
                ports->refresh_if_due([&] {
                    return be::isolated_capture(db_path,declarations,port,ticks(),excubitor::secrets::host_name());
                });
                next_attempt = ticks() + 1000;
            }
#endif
            if (std::chrono::steady_clock::now()>=next_overview) {
                bool published=false;
                try {
#ifdef EXCUBITOR_COLLECTION_FIXTURE
                    auto doc=observe ? fixture->observe(boot.node) :
                        local_overview.generate(db_path,boot.node,excubitor::test::saved_peer);
#else
                    auto doc=local_overview.generate(db_path,boot.node);
#endif
                    if (doc) published=overview->publish(overview->generation(),200,*doc);
                    else overview->clear(); // unsupported ownership: no partial view
                } catch (const std::exception&) {
                    // Keep the previous snapshot, including its original generation time.
                }
                next_overview=std::chrono::steady_clock::now()+std::chrono::seconds(published?10:1);
            }
#ifdef EXCUBITOR_COLLECTION_FIXTURE
            if (!replay && !observe) {
                const auto tick = fixture->tick();
                if (tick==be::HostCollector::Result::stored) collected=true;
                if (tick==be::HostCollector::Result::failed) {
                    collected=false;
                    log_line(40,"Isolated observation tick failed");
                }
            }
#endif
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
#ifdef EXCUBITOR_COLLECTION_FIXTURE
        fixture->writer.stop();
        if (fixture->view) fixture->view->clear();
#endif
        relay.stop();
        return 0;
    }

    // Node's openDb: create data/, apply the schema. A failure ends the boot like Node's does.
    std::unique_ptr<excubitor::db::Database> retention_db;
    try {
        std::filesystem::create_directories(data_dir);
        apply_boot_schema(db_path,true);
        retention_db = std::make_unique<excubitor::db::Database>(db_path);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
#ifndef EXCUBITOR_COLLECTION_FIXTURE
    // No service control on read-only or safe boots. An absent or rejected link
    // must leave the existing local management interface usable.
    const bool controls_services = standalone && !args.safe && lease && identity && !identity->empty();
    const auto read_service_link = []() -> std::optional<excubitor::chain::ServiceLink> {
        try {
            const auto& env = excubitor::env::process_reader();
            excubitor::secrets::MasterKeys keys(env);
            excubitor::secrets::ConfigStore config(env, keys);
            auto link = excubitor::chain::read_service_link(config.service_runtime_config("excubitor"));
            if (!link.link) log_line(30, "service-link disabled", Json{{"reason", link.reason}});
            return std::move(link.link);
        } catch (const std::exception&) {
            log_line(50, "service-link initialization failed");
            return std::nullopt;
        }
    };
    const auto linked_catalog = [&inventory]() -> std::shared_ptr<const Json> {
        const auto current = inventory.load();
        if (!current || g_stopping) return std::make_shared<const Json>(Json::object());
        return {current, &current->catalog};
    };
    if (standalone && !restricted_mode) {
        try {
            be::FullBackendOptions features;
            features.root = root;
            features.db_path = db_path;
            features.boot = boot;
            features.env = &excubitor::env::process_reader();
            features.log = log_named;
            features.control = controls_services;
            features.edits_settings =
                excubitor::secrets::settings_entrance(excubitor::env::process_reader()) == excubitor::secrets::SettingsEntrance::pages;
            if (controls_services) features.service_link = read_service_link();
            features.linked_catalog = linked_catalog;
            features.on_version = [&health](const std::string& version) { health.set_version(version); };
            features.on_monitor_round = [&health] { health.set_monitor_checked_at(excubitor::process::iso_now()); };
            full = std::make_unique<be::FullBackend>(std::move(features));
            if (const auto current = control_catalog.load()) full->use_catalog(*current);
        } catch (const std::exception& error) {
            log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
            relay.stop();
            return 1;
        }
    }
#endif
    be::RetentionLoop retention({
        [&root] {
            return excubitor::db::retention_config_of(
                excubitor::catalog::load_root_catalog(excubitor::env::process_reader(), root).catalog);
        },
        [&retention_db](const excubitor::db::RetentionConfig& config) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch()).count();
            return excubitor::db::sweep_retention_once(*retention_db, config, now);
        },
        [](int level, const std::string& message, const std::string& detail) {
            Json fields = Json::object();
            if (level >= 40) fields["err"] = detail;
            else fields["liveness_deleted"] = std::stoll(detail);
            log_line(level, message, fields);
        },
    });

    if (standalone) {
#if defined(__linux__) && !defined(EXCUBITOR_COLLECTION_FIXTURE)
        std::unique_ptr<be::OwnerReceiver> receiver;
        const auto directory=excubitor::env::get("EXCUBITOR_OWNER_RECEIVER_DIR");
        if (directory && !directory->empty() && options.settings && !options.access_guard &&
            excubitor::env::get("EXCUBITOR_RESTRICTED")=="1") {
            try { receiver=std::make_unique<be::OwnerReceiver>(*directory); }
            catch (...) { log_line(40,"Owner receiver unavailable"); }
        }
#endif
#ifndef EXCUBITOR_COLLECTION_FIXTURE
        if (full) full->start();
#endif
        relay.start();
        retention.start();
#ifndef EXCUBITOR_COLLECTION_FIXTURE
        // Where the features run, the entrance is theirs: one ledger, one lock.
        std::unique_ptr<excubitor::db::SharedDatabase> chain_db;
        std::unique_ptr<excubitor::chain::ServiceEntrance> entrance;
        if (controls_services && !full) {
            try {
                if (auto link = read_service_link()) {
                    excubitor::chain::EntranceOptions entry;
                    entry.link = std::move(link);
                    entry.lock_path = lapilli::fs::to_utf8(data_dir / "chains.lock");
                    entry.catalog = linked_catalog;
                    entry.log = log_line;
                    entry.request = excubitor::local_control::request_service_units;
                    chain_db = std::make_unique<excubitor::db::SharedDatabase>(db_path);
                    entrance = std::make_unique<excubitor::chain::ServiceEntrance>(*chain_db, std::move(entry));
                    log_line(30, "service-link local IPC started");
                }
            } catch (const std::exception&) {
                log_line(50, "service-link initialization failed");
            }
        }
#endif
        log_line(30,"local HTTP started; unmigrated routes unavailable");
        auto next_catalog = ticks() + 1000;
        auto next_summary = ticks();
        auto generation = inventory.load();
        while (!g_stopping) {
            if (ticks() >= next_catalog) {
                try {
                    const auto loaded = excubitor::catalog::load_root_catalog(
                        excubitor::env::process_reader(), root, &fragment_cache);
                    publish_inventory(loaded);
                    const auto& next=loaded.catalog;
                    if (inventory.load() != generation || next.at("services") != native_services) {
                        generation = inventory.load();
                        next_summary = ticks();
                        ports->invalidate();
                        publish_catalog(next);
                        published_reads.store(generation);
#ifndef EXCUBITOR_COLLECTION_FIXTURE
                        if (full) full->use_catalog(next);
#endif
                    }
                } catch (...) {
                    ports->invalidate();
                    inventory.store(nullptr);
                    control_catalog.store(nullptr);
                    native_services = nullptr;
                    overview->clear();
                }
#ifdef __linux__
                try { if(inventory.load()) sweep.tick(db_path,root); else sweep.clear(); }
                catch(...) { sweep.clear(); }
                if (inventory.load()) {
                    try { be::local_queue::discard_one(db_path); }
                    catch (...) { log_line(40,"local queue discard pending"); }
                }
#endif
                next_catalog = ticks() + 1000;
            }
            // Only the existing passive local projection is eligible. A catalog with
            // probes or peers without a snapshot must never produce a partial view.
            if (!inventory.load()) {
                overview->clear();
            } else if (ticks() >= next_summary) {
                bool published = false;
                try {
                    const auto doc = local_overview.generate(db_path, boot.node);
                    if (doc) published = overview->publish(overview->generation(), 200, *doc);
                    else overview->clear();
                } catch (const std::exception&) {
                    // Preserve the previous timestamp on a transient database failure.
                }
                next_summary = ticks() + (published ? 10000 : 1000);
            }
            if (native_services.is_array()) ports->refresh_if_due([&]() -> excubitor::process::PortCapture {
                excubitor::process::PortCapture batch;
                batch.captured_ms = ticks();
#ifdef __linux__
                batch.listeners = excubitor::process::checked_linux_listeners(port);
#elif defined(_WIN32)
                auto listeners = excubitor::process::raw_listeners();
                for (const auto& row : listeners) {
                    if (row.pid==current_pid() && row.address=="127.0.0.1" && row.port==port) {
                        batch.listeners = std::move(listeners);
                        break;
                    }
                }
#endif
                if (!batch.listeners) return batch;
                batch.services = native_services;
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                return be::service_capture(db_path, now, excubitor::secrets::host_name(), std::move(batch));
            }, 300);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
#ifndef EXCUBITOR_COLLECTION_FIXTURE
        entrance.reset();
        const bool operations_ended = !full || full->stop();
#endif
        retention.stop();
        relay.stop();
#ifndef EXCUBITOR_COLLECTION_FIXTURE
        // A build may go on for half an hour: this process ends without it, and the next one says it was interrupted.
        if (!operations_ended) std::_Exit(0);
#endif
        return 0;
    }

}
