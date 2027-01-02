// Domain: http-api
#include "backend/local_overview.hpp"
#include "process/port_rules.hpp"
#include <algorithm>
#include <set>
#include <lapilli/text.hpp>
#include "common/js_object.hpp"

namespace excubitor::backend {
using lapilli::Json;
using scanner::Millis;
namespace {
Millis wall_time() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
// Same groupOverviewServices reduction for both local and saved peer components.
Json reduce_group(const std::string& project,Json components) {
    auto name=project;
    std::set<std::string> seen;
    Json versions=Json::array();
    std::size_t active=0,up=0,observed=0;
    bool startup=false;
    for (const auto& c:components) {
        if (components.size()==1 || c.at("code")==project) name=c.at("name").get<std::string>();
        const auto& version=c.at("version");
        if (version.is_string() && version!="" && seen.insert(version.get<std::string>()).second)
            versions.push_back(version);
        if (c.at("disabled")==true) continue;
        ++active;
        observed+=c.at("observed")==true;
        up+=c.at("observed")==true && c.at("state")=="up";
        startup|=c.at("startup")==true;
    }
    return Json{{"code",project},{"name",name},{"state",!up?"down":up==active?"up":"partial"},
                {"observed",active>0 && observed==active},{"startup",startup},
                {"versions",std::move(versions)},{"components",std::move(components)}};
}

bool name_less(const std::string& a,const std::string& b,bool& supported) {
    auto ascii=[](unsigned char c){return c>=32 && c<=126;};
    if (a!=b && (!std::ranges::all_of(a,ascii) || !std::ranges::all_of(b,ascii))) supported=false;
    return js::locale_compare(a,b)<0;
}

bool valid_clock(const Json& value) {
    return value.is_null() || (value.is_number_integer() && value>=0 && value<=9007199254740991LL);
}

// Input is the projection of an already received PeerPollState, never a URL.
std::optional<Json> peer_site(const std::string& id,const std::string& fallback,
                              const PeerSnapshot& state,Millis now,Millis stale_after) {
    if (state.status!="up" && state.status!="down" && state.status!="pending" &&
        state.status!="unauthorized" && state.status!="unregistered") return {};
    const auto& payload=state.payload;
    Json site{{"id",id},{"name",fallback},{"local",false},{"connected",state.status=="up"},
              {"checked_at",nullptr},{"stale",true},{"services",Json::array()}};
    if (payload.is_null()) return site;
    const auto& checked=payload.at("scan").at("completed_at");
    const auto& services=payload.at("services");
    if (!valid_clock(checked) || !payload.at("node").is_string() || !services.is_array()) return {};
    site["name"]=payload.at("node");
    site["checked_at"]=checked;
    site["stale"]=checked.is_null() || checked==0 || now-checked.get<Millis>()>stale_after;
    std::map<std::string,Json> members;
    std::vector<std::string> order;
    for (const auto& c:services) {
        const auto& h=c.at("health");
        const auto& status=h.at("state");
        const bool known=status=="up" || status=="down";
        const auto startup=c.value("startup",Json(nullptr));
        const auto& version=h.at("reported_version");
        if ((!known && status!="unknown" && status!="unmonitored") || !c.at("name").is_string() ||
            !valid_clock(h.at("checked_at")) || (!startup.is_null() && !startup.is_boolean()) ||
            (!version.is_null() && !version.is_string())) return {};
        const auto code=c.at("code").get<std::string>();
        const auto project=c.at("project_code").is_null()?code:c.at("project_code").get<std::string>();
        auto [it,added]=members.try_emplace(project,Json::array());
        if (added) order.push_back(project);
        it->second.push_back(Json{{"project",project},{"code",code},{"name",c.at("name")},
            {"state",status=="up"?"up":"down"},{"observed",known},{"checked_at",h.at("checked_at")},
            {"version",version},{"startup",startup},{"subdomain",nullptr},{"frontend_url",nullptr},{"disabled",false}});
    }
    auto& groups=site["services"];
    for (const auto& project:order) groups.push_back(reduce_group(project,std::move(members.at(project))));
    bool supported=true;
    std::stable_sort(groups.begin(),groups.end(),[&](const Json& a,const Json& b) {
        return name_less(a.at("name").get_ref<const std::string&>(),b.at("name").get_ref<const std::string&>(),supported);
    });
    if (!supported) return {};
    return site;
}
}

// src/launch/router.ts readProjectView + src/overview/snapshot.ts collectOverview.
std::optional<Json> compose_local_overview(const std::string& path,const std::string& node,
    const Json& services,const scanner::Snapshot& health,Millis now,
    const PeerReader& peers,Millis peer_stale) {
    if (node.empty() || !services.is_array() || services.empty() ||
        !health.completed_at || !health.interval_ms || *health.interval_ms<10000 ||
        *health.interval_ms>INT64_MAX/3 || health.services.size()!=services.size()) return {};
    db::Database database(path,db::Database::Mode::read_only);
    database.exec("PRAGMA busy_timeout=300; PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
    Json sites=Json::array();
    if (!peers) {
        if (!database.all("SELECT 1 FROM remote_peers WHERE enabled=1 LIMIT 1").empty()) return {};
    } else {
        if (peer_stale<=0) return {};
        for (const auto& row:database.all("SELECT id,name FROM remote_peers WHERE enabled=1 ORDER BY name ASC")) {
            const auto& id=std::get<std::string>(row[0]);
            auto remote=peer_site(id,std::get<std::string>(row[1]),peers(database,id),now,peer_stale);
            if (!remote) return {};
            sites.push_back(std::move(*remote));
        }
    }
    auto profiles = database.all("SELECT configured,auto_launch,selection FROM launch_profile WHERE id=1");
    auto details = database.all("SELECT s.code,si.package_version,si.last_seen_at FROM services s LEFT JOIN service_instances si "
                                "ON si.service_id=s.id WHERE s.is_active=1");
    database.exec("COMMIT");
    bool configured=false;
    std::set<std::string> selected;
    if (!profiles.empty()) {
        const auto& profile=profiles.front();
        configured=std::get<Millis>(profile[0])!=0;
        if (std::get<Millis>(profile[1])!=0) {
            auto selection=lapilli::json::try_parse(std::get<std::string>(profile[2]));
            if (selection && selection->is_array())
                for (const auto& id:*selection) if (id.is_string()) selected.insert(id.get<std::string>());
        }
    }
    struct Detail { db::Value version; Millis last_seen; bool ambiguous=false; };
    std::map<std::string,Detail> details_by_code;
    for (const auto& row:details) {
        const auto* timestamp=std::get_if<Millis>(&row[2]);
        const auto last=timestamp ? std::max<Millis>(0,*timestamp) : 0;
        auto [it,added]=details_by_code.emplace(std::get<std::string>(row[0]),Detail{row[1],last});
        if (!added && it->second.version!=row[1]) return {};
        if (!added && it->second.last_seen!=last) it->second.ambiguous=true;
    }
    if (details_by_code.size()!=services.size()) return {};
    std::map<std::string,std::vector<const Json*>> projects;
    std::vector<std::string> order;
    std::set<std::string> codes;
    for (const auto& svc:services) {
        const auto code=svc.at("code").get<std::string>();
        if (!codes.insert(code).second || !details_by_code.contains(code) || !health.services.contains(code)) return {};
        const auto project=svc.value("project_code",code);
        auto& members=projects[project];
        if (members.empty()) order.push_back(project);
        members.push_back(&svc);
    }

    struct Ranked { Json group; bool complete; Millis last_seen; bool ambiguous; std::string display; };
    std::vector<Ranked> ranked;
    for (const auto& project:order) {
        const auto& members=projects.at(project);
        std::string display;
        Json components=Json::array();
        bool frontend=false,complete=false,ambiguous=false;
        Millis last_seen=0;
        for (const auto* member:members) {
            const auto& svc=*member;
            const auto code=svc.at("code").get<std::string>();
            const auto& detail=details_by_code.at(code);
            last_seen=std::max(last_seen,detail.last_seen);
            ambiguous|=detail.ambiguous;
            const auto label=svc.at("name").get<std::string>();
            if (display.empty() && lapilli::text::ascii_lower(label)!=lapilli::text::ascii_lower(code))
                display=label;
            const auto present=[&](const char* key) {
                return svc.contains(key) && svc.at(key).is_string() && svc.at(key)!="";
            };
            if (!frontend && (present("domain") || present("subdomain") || present("frontend_url"))) {
                frontend=true;
                complete=!project.empty() && present("domain") && present("subdomain");
            }
            const auto& result=health.services.at(code);
            const bool known=result.reason!="not_configured";
            if (!known && result.ok) return {};
            const bool disabled=svc.value("disabled",false);
            const bool start=configured ? selected.contains(code) : svc.value("autostart",false);
            auto version=result.reported_version;
            if (!version) version=db::as_text(detail.version);
            components.push_back(Json{{"project",project},{"code",code},{"name",svc.at("name")},
                {"state",result.ok?"up":"down"},{"observed",known},{"checked_at",*health.completed_at},
                {"version",version?Json(*version):Json(nullptr)},{"startup",start},
                {"subdomain",svc.value("subdomain",Json(nullptr))},{"frontend_url",svc.value("frontend_url",Json(nullptr))},
                {"disabled",disabled}});
        }
        auto group=reduce_group(project,std::move(components));
        ranked.push_back({std::move(group),complete,last_seen,ambiguous,display.empty()?project:display});
    }
    // The second stable sort (overview name) takes priority over readProjectView.
    // Decline the entire document if the ordering needs unsupported collation.
    bool supported=true;
    std::stable_sort(ranked.begin(),ranked.end(),[&](const Ranked& a,const Ranked& b) {
        const auto& left=a.group.at("name").get_ref<const std::string&>();
        const auto& right=b.group.at("name").get_ref<const std::string&>();
        if (left!=right) return name_less(left,right,supported);
        if (a.complete!=b.complete) return a.complete;
        if (a.ambiguous || b.ambiguous) supported=false;
        if (a.last_seen!=b.last_seen) return a.last_seen>b.last_seen;
        return name_less(a.display,b.display,supported);
    });
    if (!supported) return {};
    Json groups=Json::array();
    for (auto& item:ranked) groups.push_back(std::move(item.group));
    const auto stale_after=std::max<Millis>(90000,3 * *health.interval_ms);
    Json site{{"id","local"},{"name",node},{"local",true},{"connected",true},
              {"stale",now-*health.completed_at>stale_after},{"checked_at",*health.completed_at},
              {"services",std::move(groups)}};
    sites.insert(sites.begin(),std::move(site));
    return Json{{"generated_at",now},{"stale_after_ms",stale_after},{"sites",std::move(sites)}};
}


// The owner supplies an exclusive DB connection and the local probe adapter.
// Run only from the background loop. An overview retry must not repeat a
// probe, or publish an uncommitted result as a fresh observation.
std::optional<std::string> LocalHealthIntake::refresh(db::Database& store,const std::string& path,
    const std::string& node,const scanner::Sources& sources,const PeerReader& peers) {
    const auto tick=std::chrono::steady_clock::now();
    if (tick>=due_) {
        due_=tick+std::chrono::milliseconds(interval_);
        committed_=false;
        pass_.run(store,catalog_,interval_,sources);
        committed_=true;
    }
    if (!committed_) throw std::runtime_error("local observation unavailable");
    const auto latest=pass_.snapshot();
    auto doc=compose_local_overview(path,node,catalog_.at("services"),*latest,sources.now(),peers,peer_stale_);
    if (!doc) return {};
    return lapilli::json::stringify(*doc);
}

LocalHealthIntake::LocalHealthIntake(Json catalog):catalog_(std::move(catalog)) {
    const auto seconds=catalog_.value("monitor",Json::object()).value("health_interval_sec",Millis{60});
    const auto stale=catalog_.value("federation",Json::object()).value("stale_after_sec",Millis{180});
    if (seconds<10 || seconds>INT32_MAX || stale<=0 || stale>INT64_MAX/1000)
        throw std::invalid_argument("invalid observation intervals");
    interval_=seconds*1000;
    peer_stale_=stale*1000;
}

void LocalOverview::configure(const Json& catalog) {
    std::lock_guard lock(mutex_);
    services_=nullptr;
    health_={};
    due_={};
    Json safe=Json::array();
    for (const auto& svc:catalog.at("services")) {
        // No second owner for a probe, OS inventory or process check.
        if (svc.contains("health") || svc.contains("process_match") ||
            !process::managed_ports_for_service(svc).empty()) return;
        Json item=Json::object();
        for (auto key:{"code","name","project_code","autostart","disabled","domain","subdomain","frontend_url"})
            if (svc.contains(key)) item[key]=svc.at(key);
        safe.push_back(std::move(item));
    }
    auto seconds=catalog.value("monitor",Json::object()).value("health_interval_sec",Millis{60});
    if (seconds<10 || seconds>INT32_MAX) return;
    const auto stale=catalog.value("federation",Json::object()).value("stale_after_sec",Millis{180});
    peer_stale_=stale>0 && stale<=INT64_MAX/1000 ? stale*1000 : 0;
    interval_=seconds*1000;
    services_=std::move(safe);
}

std::optional<std::string> LocalOverview::generate(const std::string& path,const std::string& node,const PeerReader& peers) {
    std::lock_guard lock(mutex_);
    if (services_.empty()) return {};
    const auto tick=std::chrono::steady_clock::now();
    if (!health_.completed_at || tick>=due_) {
        health_=scanner::unconfigured_pass(services_,interval_,wall_time);
        due_=tick+std::chrono::milliseconds(interval_);
    }
    auto doc=compose_local_overview(path,node,services_,health_,wall_time(),peers,peer_stale_);
    if (!doc) return {};
    return lapilli::json::stringify(*doc);
}
} // namespace excubitor::backend
