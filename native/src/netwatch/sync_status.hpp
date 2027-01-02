// Domain: network-watch
#pragma once
#include <lapilli/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::netwatch {
using Millis = std::int64_t;
struct Entry { std::string id; Millis expires_at; };
enum class Observation { initial, missing, failed, received };
struct Snapshot {
    std::vector<Entry> entries;
    Observation observation;
    std::optional<std::string> text;
};
// A trusted caller must supply one authorized registry generation and replace
// it on any scope change. No raw target, actor, reason or diagnostic in output.
struct Source { std::function<std::optional<Snapshot>()> read; };
using CurrentSource = std::function<std::shared_ptr<const Source>()>;
namespace detail {
inline std::optional<Millis> timestamp(std::string_view s) {
    using namespace std::chrono;
    if (s.size()<20 || s[4]!='-' || s[7]!='-' || s[10]!='T' || s[13]!=':' || s[16]!=':') return {};
    const auto digits=[&](std::size_t i,int count){
        int value=0;
        while (count-->0) {
            if (s[i]<'0' || s[i]>'9') return -1;
            value=value*10+s[i++]-'0';
        }
        return value;
    };
    const int y=digits(0,4),m=digits(5,2),d=digits(8,2);
    const year_month_day day_value{year{y},month{static_cast<unsigned>(m)},day{static_cast<unsigned>(d)}};
    const int h=digits(11,2),min=digits(14,2),sec=digits(17,2);
    if (y<0 || !day_value.ok() || h<0 || h>23 || min<0 || min>59 || sec<0 || sec>59) return {};
    std::size_t i=19;
    int ms=0;
    if (s[i]=='.') {
        const auto first=++i;
        int scale=100;
        while (i<s.size() && s[i]>='0' && s[i]<='9') {
            ms+=(s[i++]-'0')*scale;
            scale/=10;
        }
        if (i==first) return {};
    }
    int offset=0;
    if (s.substr(i)!="Z") {
        if (s.size()-i!=6 || (s[i]!='+' && s[i]!='-') || s[i+3]!=':') return {};
        const int oh=digits(i+1,2),om=digits(i+4,2);
        if (oh<0 || oh>23 || om<0 || om>59) return {};
        offset=(s[i]=='+'?1:-1)*(oh*60+om);
    }
    return duration_cast<milliseconds>(sys_days{day_value}.time_since_epoch()).count()+
        ((h*60+min-offset)*60+sec)*1000+ms;
}

struct Status {
    std::string_view state="error";
    std::optional<Millis> at;
    std::set<std::string> applied, rejected;
};
inline Status interpret(const Snapshot& snapshot,Millis now) {
    Status result;
    if (!snapshot.text) {
        if (snapshot.observation==Observation::initial) result.state={};
        if (snapshot.observation==Observation::missing) result.state="missing";
        return result;
    }
    if (snapshot.observation!=Observation::received) return {};
    std::string_view text=*snapshot.text;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const auto doc=lapilli::json::try_parse(text,{1u<<20,65536,16});
    if (!doc || !doc->is_object() || doc->at("format")!="excubitor-netwatch-firewall-status" ||
        doc->at("version")!=1 || !doc->at("synced_at").is_string() ||
        !doc->at("applied").is_array() || !doc->at("rejected").is_array()) return {};
    const auto& error=doc->at("error");
    if (!error.is_null() && !error.is_string()) return {};
    const auto at=timestamp(doc->at("synced_at").get_ref<const std::string&>());
    if (!at || *at>now) return {};
    for (const auto& id:doc->at("applied")) result.applied.insert(id.get<std::string>());
    for (const auto& row:doc->at("rejected")) {
        if (!row.at("reason").is_string()) return {};
        result.rejected.insert(row.at("id").get<std::string>());
    }
    result.at=at;
    if (error.is_null() || error.get_ref<const std::string&>().empty())
        result.state=now>*at+180000 ? "stale" : "ok";
    return result;
}
} // namespace detail

// Last reported membership only. Never a permission or proof of live enforcement.
// Absence of a complete authorized inventory yields no view, including no count.
inline std::optional<lapilli::Json> sync_view(const CurrentSource& current,Millis now) {
    using lapilli::Json;
    try {
        if (!current) return {};
        const auto source=current();
        if (!source) return {};
        auto snapshot=source->read();
        if (!snapshot || source!=current()) return {};
        detail::Status status;
        try { status=detail::interpret(*snapshot,now); }
        catch (const Json::exception&) { status={}; }
        auto& entries=snapshot->entries;
        std::erase_if(entries,[now](const Entry& e){return e.expires_at<=now;});
        std::stable_sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b){
            return a.expires_at<b.expires_at;
        });
        std::set<std::string> seen;
        auto rows=Json::array();
        for (const auto& e:entries) {
            if (e.id.empty() || !seen.insert(e.id).second) return {};
            const auto state=status.rejected.contains(e.id) ? "rejected" :
                             status.applied.contains(e.id) ? "applied" : "pending";
            rows.push_back(Json::array({e.id,state}));
        }
        Json view{{"state",status.state.empty()?Json(nullptr):Json(std::string(status.state))},
                  {"at",status.at?Json(*status.at):Json(nullptr)},{"rows",std::move(rows)}};
        if (source!=current()) return {};
        return view;
    } catch (...) { return {}; }
}
} // namespace excubitor::netwatch
