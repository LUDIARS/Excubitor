// Domain: service-startup
#include "process/port_rules.hpp"
#include "common/number_text.hpp"
#include "process/port_cache.hpp"
#include <stdexcept>

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

namespace excubitor::process {
namespace {

// JS tests the patterns against `${name}\n${commandLine}` with ^ and $ meaning the whole text.
// std::regex implementations differ on whether ^ and $ also match at line breaks, so the text is
// framed with \x01 ... \x02 and the patterns spell those instead of ^ and $.
const std::vector<std::regex>& forwarder_patterns() {
    static const std::vector<std::regex> patterns = [] {
        const auto flags = std::regex::ECMAScript | std::regex::icase;
        return std::vector<std::regex>{
            std::regex("orbstack", flags),
            std::regex("com[.]docker[.](backend|vpnkit|proxy)", flags),
            std::regex("(\\x01|[\\\\/])vpnkit([.]exe)?(\\s|\\x02)", flags),
            std::regex("(\\x01|[\\\\/])docker-proxy([.]exe)?(\\s|\\x02)", flags),
            std::regex("(\\x01|[\\\\/])wslrelay([.]exe)?(\\s|\\x02)", flags),
            std::regex("docker desktop", flags),
            std::regex("rancher desktop", flags),
            std::regex("(\\x01|[\\\\/])(limactl|colima)(\\s|\\x02)", flags),
        };
    }();
    return patterns;
}

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_tailscaled(std::string_view name) {
    const std::string lower = lower_ascii(name);
    return lower == "tailscaled" || lower == "tailscaled.exe";
}

/** A JS number (Json number) that is a port; nullopt for anything else (typeof !== 'number'). */
std::optional<long long> number_of(const Json& value) {
    if (value.is_number_integer() || value.is_number_unsigned()) return value.get<long long>();
    if (value.is_number_float()) return static_cast<long long>(value.get<double>());
    return std::nullopt;
}

} // namespace

bool is_container_port_forwarder(const std::optional<ProcessDescription>& process) {
    if (!process) return false;
    const std::string text = "\x01" + process->name.value_or("") + "\n" + process->command_line.value_or("") + "\x02";
    return std::any_of(forwarder_patterns().begin(), forwarder_patterns().end(),
                       [&](const std::regex& pattern) { return std::regex_search(text, pattern); });
}

bool is_tailscale_address(std::string_view address) {
    std::string bare(address);
    if (!bare.empty() && bare.front() == '[') bare.erase(0, 1);
    if (!bare.empty() && bare.back() == ']') bare.pop_back();
    if (const std::size_t zone = bare.find('%'); zone != std::string::npos) bare.erase(zone);
    bare = lower_ascii(bare);
    if (bare.rfind("fd7a:115c:a1e0:", 0) == 0) return true;
    std::vector<int> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = bare.find('.', start);
        const std::string part = bare.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 ||
            !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            return false;
        }
        const int value = require_integer<int>(part);
        if (value > 255) return false;
        parts.push_back(value);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return parts.size() == 4 && parts[0] == 100 && parts[1] >= 64 && parts[1] <= 127;
}

bool is_tailscale_serve_binding(const PortBinding& binding) {
    return binding.process_name && !binding.process_name->empty() && is_tailscaled(*binding.process_name) &&
           is_tailscale_address(binding.address);
}

bool uses_tailscale_serve(const Json& service) {
    const Json* value = &service;
    Json parsed;
    if (service.is_string()) {
        auto result = lapilli::json::try_parse(service.get<std::string>());
        if (!result) return false;
        parsed = std::move(*result);
        value = &parsed;
    }
    if (!value->is_object()) return false;
    const auto found = value->find("tailscale_serve");
    return found != value->end() && found->is_boolean() && found->get<bool>();
}

std::vector<PortListener> listeners_for_service(const Json& service, const std::vector<PortListener>& listeners) {
    if (!uses_tailscale_serve(service)) return listeners;
    std::vector<PortListener> out;
    for (const PortListener& listener : listeners) {
        if (std::none_of(listener.bindings.begin(), listener.bindings.end(), is_tailscale_serve_binding)) {
            out.push_back(listener);
            continue;
        }
        PortListener kept_listener;
        kept_listener.port = listener.port;
        for (const PortBinding& binding : listener.bindings) {
            if (!is_tailscale_serve_binding(binding)) kept_listener.bindings.push_back(binding);
        }
        if (kept_listener.bindings.empty()) continue;
        for (const PortBinding& binding : kept_listener.bindings) {
            if (binding.pid > 0 &&
                std::find(kept_listener.pids.begin(), kept_listener.pids.end(), binding.pid) == kept_listener.pids.end()) {
                kept_listener.pids.push_back(binding.pid);
            }
            if (binding.process_name && !binding.process_name->empty() &&
                std::find(kept_listener.process_names.begin(), kept_listener.process_names.end(), *binding.process_name) ==
                    kept_listener.process_names.end()) {
                kept_listener.process_names.push_back(*binding.process_name);
            }
        }
        out.push_back(std::move(kept_listener));
    }
    return out;
}

std::vector<ManagedPort> managed_ports_for_service(const Json& service) {
    std::vector<ManagedPort> out;
    std::set<long long> seen;
    const auto add = [&](std::string role, const Json* port, std::optional<std::string> env) {
        if (port == nullptr) return;
        const auto number = number_of(*port);
        if (!number || seen.count(*number)) return;
        seen.insert(*number);
        out.push_back({std::move(role), *number, std::move(env)});
    };
    const auto field = [&](const char* key) -> const Json* {
        const auto found = service.find(key);
        return found == service.end() ? nullptr : &*found;
    };
    if (!service.is_object()) return out;
    const Json* component = field("component");
    add(component && component->is_string() ? component->get<std::string>() : "service", field("port"), std::nullopt);
    add("frontend", field("frontend_port"), std::nullopt);
    add("backend", field("backend_port"), std::nullopt);
    if (const Json* ports = field("ports"); ports && ports->is_array()) {
        for (const Json& entry : *ports) {
            if (!entry.is_object()) continue;
            const auto role = entry.find("role");
            const auto port = entry.find("port");
            const auto env = entry.find("env");
            add(role != entry.end() && role->is_string() ? role->get<std::string>() : "",
                port == entry.end() ? nullptr : &*port,
                env != entry.end() && env->is_string() ? std::optional<std::string>(env->get<std::string>()) : std::nullopt);
        }
    }
    return out;
}

bool is_local_process_runtime(std::string_view runtime) {
    return runtime == "node" || runtime == "python" || runtime == "dev-process-md" || runtime == "app" || runtime == "native";
}

namespace {
bool development_pair(const Json& a, const Json& b) {
    if (!a.contains("project_code") || !a.at("project_code").is_string() ||
        a.at("project_code")=="" || !b.contains("project_code") || b.at("project_code")!=a.at("project_code"))
        return false;
    auto derived=[](const Json& dev, const Json& main) {
        return dev.contains("develop_derived") && dev.at("develop_derived")==true &&
               dev.contains("develop_from") && dev.at("develop_from")==main.at("code");
    };
    return derived(a,b) || derived(b,a);
}

Json listener_view(const PortListener& listener) {
    auto bindings=Json::array();
    for (const auto& b : listener.bindings) {
        Json item{{"address",b.address},{"pid",b.pid}};
        if (b.process_name) item["processName"]=*b.process_name;
        bindings.push_back(std::move(item));
    }
    return Json{{"port",listener.port},{"pids",listener.pids},{"processNames",listener.process_names},
                {"bindings",std::move(bindings)}};
}

Json valid_port(const Json& value) {
    if (!value.is_number()) return nullptr;
    const double n=value.get<double>();
    if (!(n>=1 && n<=65535) || static_cast<int>(n)!=n) return nullptr;
    return static_cast<int>(n);
}
} // namespace

std::optional<PortSnapshot> PortSnapshot::build(const Json& services,
        const std::map<std::string,std::string>& states, const std::optional<ListenerSample>& sample) {
    if (!sample || !services.is_array()) return std::nullopt;
    for (const auto& raw : sample->rows)
        if (raw.port<1 || raw.port>65535 || raw.address.empty()) return std::nullopt;
    auto names=sample->names;
    std::erase_if(names,[](const auto& pair){ return pair.second.empty(); });
    PortSnapshot snapshot;
    auto listeners=Json::array();
    for (auto& listener : group_listeners(sample->rows,names)) {
        listeners.push_back(listener_view(listener));
        snapshot.by_port_.emplace(listener.port,std::move(listener));
    }
    struct Declaration {
        const Json* service;
        std::string code, role, state;
        int port;
        bool simultaneous=false;
    };
    std::vector<Declaration> declarations;
    std::map<int,std::vector<std::size_t>> groups;
    for (const auto& service : services) {
        const auto code=service.at("code").get<std::string>();
        const auto state=states.find(code);
        for (const auto& managed : managed_ports_for_service(service)) {
            if (managed.port<1 || managed.port>65535) return std::nullopt;
            const int port=static_cast<int>(managed.port);
            groups[port].push_back(declarations.size());
            declarations.push_back({&service,code,managed.role,state==states.end()?"unknown":state->second,port});
        }
    }
    auto conflicts=Json::array();
    for (const auto& [port,indices] : groups) {
        auto codes=Json::array();
        for (auto i : indices) {
            auto& current=declarations[i];
            bool duplicate=false;
            for (auto j : indices) {
                if (i==j) continue;
                const auto& other=declarations[j];
                if (!development_pair(*current.service,*other.service)) duplicate=true;
                else if (current.state=="running" && other.state=="running") current.simultaneous=true;
            }
            if (duplicate) codes.push_back(current.code+":"+current.role);
        }
        if (codes.size()>1) conflicts.push_back(Json{{"port",port},{"codes",std::move(codes)}});
    }
    auto rows=Json::array();
    bool any=false;
    for (const auto& d : declarations) {
        std::vector<PortListener> visible;
        if (auto it=snapshot.by_port_.find(d.port); it!=snapshot.by_port_.end())
            visible=listeners_for_service(*d.service,{it->second});
        const bool listening=!visible.empty();
        const bool conflict=listening && (d.state!="running" || d.simultaneous);
        any |= conflict;
        rows.push_back(Json{{"code",d.code},{"name",d.service->at("name")},{"role",d.role},
            {"port",d.port},{"state",d.state},{"listening",listening},
            {"pids",listening?Json(visible.front().pids):Json::array()},
            {"processNames",listening?Json(visible.front().process_names):Json::array()},
            {"conflict",conflict}});
    }
    snapshot.report_=Json{{"listeners",std::move(listeners)},{"declaredConflicts",std::move(conflicts)},
                          {"services",std::move(rows)},{"hasConflict",any}};
    return snapshot;
}

Json PortSnapshot::service_fields(const Json& row, const std::string& local_hostname) const {
    const auto field=[&](const char* key) -> Json { return row.contains(key)?row.at(key):Json(nullptr); };
    const Json observed=valid_port(field("port"));
    Json catalog=field("catalog_snapshot");
    bool invalid=false;
    if (catalog.is_string()) {
        auto decoded=lapilli::json::try_parse(catalog.get<std::string>());
        invalid=!decoded;
        catalog=decoded?std::move(*decoded):Json(nullptr);
    }
    const bool declared=catalog.contains("port");
    const Json port=invalid?Json(nullptr):declared?valid_port(catalog.at("port")):observed;
    if (declared && !catalog.at("port").is_null() && port.is_null()) invalid=true;
    const char* source=invalid?"invalid_catalog":declared?"catalog":observed.is_null()?"none":"observation";
    Json result{{"port",port},{"observed_port",observed},{"port_source",source},
                {"port_mismatch",declared && !port.is_null() && !observed.is_null() && port!=observed},
                {"port_owner","unknown"},{"port_holder_pids",Json::array()},
                {"health_trusted",true},{"port_owner_reason",nullptr}};
    const auto host=field("host_hostname");
    if (port.is_null() || !field("docker_id").is_null() ||
        (!host.is_null() && lower_ascii(host.get<std::string>())!=lower_ascii(local_hostname))) return result;
    const auto number=port.get<int>();
    std::vector<PortListener> visible;
    if (auto it=by_port_.find(number); it!=by_port_.end())
        visible=listeners_for_service(catalog,{it->second});
    const auto label="port "+std::to_string(number);
    if (visible.empty()) {
        result["port_owner"]="free";
        auto health=field("health_ok");
        if (health==true || (health.is_number() && health!=0)) {
            result["health_trusted"]=false;
            result["port_owner_reason"]="health は ok だが "+label+" を LISTEN しているプロセスが無い (観測が古い)";
        }
        return result;
    }
    const auto& pids=visible.front().pids;
    if (pids.empty()) {
        // A known binding without a holder identity cannot establish a free port.
        result["health_trusted"]=false;
        return result;
    }
    result["port_holder_pids"]=pids;
    auto pid=field("pid");
    const bool known=pid.is_number_integer() && pid>0 && pid<=9007199254740991LL;
    if (known && std::find(pids.begin(),pids.end(),pid.get<long long>())!=pids.end()) {
        result["port_owner"]="managed";
        return result;
    }
    result["port_owner"]="unmanaged";
    result["health_trusted"]=false;
    std::string ids;
    for (auto id:pids) {
        if (!ids.empty()) ids+=", ";
        ids+=std::to_string(id);
    }
    result["port_owner_reason"]=label+" を管理外のプロセス (pid="+ids+") が握っている"+
        (known?" — Excubitor が把握している pid は "+std::to_string(pid.get<long long>()):" — Excubitor はこのサービスの pid を把握していない");
    return result;
}

PortReportCache::PortReportCache(Clock clock, std::int64_t ttl_ms)
    : clock_(std::move(clock)), ttl_ms_(ttl_ms) {
    if (!clock_ || ttl_ms_ <= 0) throw std::invalid_argument("invalid port cache timing");
}

bool PortReportCache::expired(std::int64_t now, std::int64_t captured) const {
    return captured < 0 || now < captured || now - captured >= ttl_ms_;
}

PortReportCache::View PortReportCache::view() const {
    std::lock_guard lock(mutex_);
    auto result = state_;
    if (result.captured_ms) result.stale = expired(clock_(), *result.captured_ms);
    return result;
}

void PortReportCache::invalidate() {
    std::lock_guard lock(mutex_);
    ++generation_;
    const bool pending = state_.refreshing;
    state_ = {};
    state_.refreshing = pending;
}

PortReportCache::Refresh PortReportCache::refresh_if_due(const Source& source, std::int64_t lead_ms) {
    if (lead_ms < 0 || lead_ms >= ttl_ms_) throw std::invalid_argument("invalid refresh lead time");
    std::uint64_t generation;
    {
        std::lock_guard lock(mutex_);
        if (state_.refreshing) return Refresh::busy;
        if (state_.captured_ms) {
            const auto now = clock_();
            if (!expired(now, *state_.captured_ms) && now - *state_.captured_ms < ttl_ms_ - lead_ms)
                return Refresh::current;
        }
        generation = generation_;
        state_.refreshing = true;
    }

    // Run every fallible provider operation outside the publication lock.
    std::shared_ptr<const PortSnapshot> next;
    std::int64_t captured = -1;
    bool named = false;
    try {
        auto input = source();
        captured = input.captured_ms;
        named = input.names.has_value();
        if (input.states && input.listeners) {
            ListenerSample sample{std::move(*input.listeners), {}};
            if (named) sample.names = std::move(*input.names);
            auto built = PortSnapshot::build(input.services, *input.states, std::move(sample));
            if (built && input.assemble_services) built->service_list_ = input.assemble_services(*built);
            if (built) next = std::make_shared<const PortSnapshot>(std::move(*built));
        }
    } catch (...) {
        // Do not publish partial data or source diagnostics.
    }
    std::lock_guard lock(mutex_);
    state_.refreshing = false;
    if (generation != generation_) return Refresh::superseded;
    if (!next) return Refresh::failed;
    if (expired(clock_(), captured) || (state_.captured_ms && captured <= *state_.captured_ms))
        return Refresh::expired;
    state_ = {std::move(next), captured, false, false, named};
    return Refresh::updated;
}

} // namespace excubitor::process
