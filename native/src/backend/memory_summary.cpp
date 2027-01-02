// Domain: http-api
#include "backend/memory_summary.hpp"
#include "db/sqlite.hpp"
#include "memory/observation.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>

namespace excubitor::backend {
namespace {
using lapilli::Json;
using Rows = std::vector<const db::Row*>;

Json numeric(const db::Value& v) {
    if (auto n = std::get_if<std::int64_t>(&v)) return *n;
    if (auto n = std::get_if<double>(&v); n && std::isfinite(*n)) return *n;
    return nullptr;
}

// Only fields emitted by collector.ts and wsl-sampler.ts for this source.
// Do not forward arbitrary JSON stored alongside a sample.
Json detail(const db::Value& v, const std::string& source) {
    const auto raw = db::as_text(v);
    if (!raw) return nullptr;
    const auto parsed = lapilli::json::try_parse(*raw);
    if (!parsed || !parsed->is_object()) return nullptr;
    Json value = Json::object();
    auto copy = [&](const char* key, bool text = false) {
        const auto item = parsed->find(key);
        if (item != parsed->end() && (item->is_null() || (text ? item->is_string() : item->is_number())))
            value[key] = *item;
    };
    if (source == "process") copy("procCount");
    if (source == "host") {
        copy("totalMemBytes"); copy("freeMemBytes"); copy("cpuCount");
    }
    if (source == "docker") {
        copy("container",true); copy("limitBytes"); copy("percent");
    }
    if (source == "wsl") {
        copy("side",true); copy("distro",true); copy("totalBytes"); copy("availableBytes");
        auto procs = parsed->find("procs");
        if (procs != parsed->end() && procs->is_array() &&
            std::all_of(procs->begin(),procs->end(),[](const Json& s){return s.is_string();}))
            value["procs"] = *procs;
    }
    return value;
}

Json budget(const Json* service, const Json& rss, const Json& cpu) {
    Json result{{"rss_budget_bytes",nullptr},{"cpu_budget_pct",nullptr},{"rss_ok",nullptr},
                {"cpu_ok",nullptr},{"ok",nullptr}};
    if (!service) return result;
    const auto& bytes = service->at("rss");
    const auto& percent = service->at("cpu");
    result["rss_budget_bytes"] = bytes;
    result["cpu_budget_pct"] = percent;
    if (rss.is_number()) result["rss_ok"] = rss <= bytes;
    if (cpu.is_number()) result["cpu_ok"] = cpu <= percent;
    if (rss.is_number() || cpu.is_number()) result["ok"] = result["rss_ok"] != false && result["cpu_ok"] != false;
    return result;
}

Json reduce_spark(Json values) {
    constexpr std::size_t limit = 80;
    if (values.size() <= limit) return values;
    const double step = static_cast<double>(values.size()) / limit;
    Json result = Json::array();
    for (std::size_t i=0; i<limit; ++i)
        result.push_back(values.at(static_cast<std::size_t>(std::floor(i*step))));
    result.push_back(values.back());
    return result;
}

Json leak(std::vector<memory::Point> points, std::int64_t window, double threshold) {
    Json result{{"verdict","insufficient"},{"slopeBytesPerHour",0},{"monotonicRatio",0},
                {"baselineBytes",nullptr},{"latestBytes",nullptr},{"samples",0},{"spanMs",0}};
    const auto trend = memory::detect_leak(points,window,threshold,8);
    result["samples"] = trend.samples;
    if (trend.samples < 8) return result;
    const auto& first = points[points.size()-trend.samples];
    result["baselineBytes"] = first.rss;
    result["latestBytes"] = points.back().rss;
    result["spanMs"] = points.back().at - first.at;
    if (trend.bytes_per_hour) result["slopeBytesPerHour"] = *trend.bytes_per_hour;
    if (trend.non_decreasing) result["monotonicRatio"] = *trend.non_decreasing;
    using enum memory::Verdict;
    switch (trend.verdict) {
        case insufficient: break;
        case ok: result["verdict"]="ok"; break;
        case suspect: result["verdict"]="suspect"; break;
        case leaking: result["verdict"]="leaking"; break;
    }
    return result;
}

Json card(db::Database& db, const Json& settings, const Rows& rows, std::int64_t now) {
    const auto kind = db::as_text(rows.front()->at(0)).value();
    const auto key = db::as_text(rows.front()->at(1)).value();
    const auto& services = settings.at("services");
    const Json* svc = services.contains(key) ? &services.at(key) : nullptr;
    const std::string primary = kind == "host" ? "host" : kind == "wsl" ? "wsl" :
                                svc && svc->at("docker")==true ? "docker" : "process";
    auto find = [&](const std::string& source) -> const db::Row* {
        for (auto row : rows) if (db::as_text(row->at(4)) == source) return row;
        return nullptr;
    };
    auto main = find(primary);
    if (!main) main = rows.front();
    const auto metrics = find("metrics");
    const auto& row = *main;
    const Json& policy = kind == "wsl" ? settings.at("wsl") : svc ? *svc : settings.at("defaults");
    auto window = policy.at("window").get<std::int64_t>();
    auto since = now - window;
    auto instance = db::as_text(row[2]);
    if (kind == "service") {
        if (auto start = db::as_integer(row[3]); start && *start) since = std::max(since,*start);
    } else instance.reset();
    std::string sql = "SELECT sampled_at,rss_bytes,cpu_pct FROM memory_samples "
                      "WHERE target_kind=? AND target_key=? AND sampled_at>=? AND source=?";
    std::vector<db::Value> params{kind,key,since,primary};
    if (instance && !instance->empty()) {
        sql += " AND service_instance_id=?";
        params.emplace_back(*instance);
    }
    Json rss = Json::array(), cpu = Json::array();
    std::vector<memory::Point> points;
    for (const auto& sample : db.all(sql+" ORDER BY sampled_at ASC",params)) {
        const auto t = db::as_integer(sample[0]).value();
        if (auto bytes = db::as_integer(sample[1]); bytes && *bytes>=0) {
            rss.push_back(Json{{"t",t},{"rss",*bytes}});
            if (kind != "host") points.push_back({t,static_cast<memory::Bytes>(*bytes)});
        }
        if (auto pct = numeric(sample[2]); !pct.is_null()) cpu.push_back(Json{{"t",t},{"cpu",pct}});
    }
    const std::string name = kind=="host" ? "マシン全体" : svc ? svc->at("name").get<std::string>() : key;
    return Json{{"target_kind",kind},{"target_key",key},{"name",name},{"primary_source",primary},
                {"rss_bytes",numeric(row[6])},{"heap_used_bytes",metrics ? numeric(metrics->at(7)) : Json(nullptr)},
                {"heap_total_bytes",metrics ? numeric(metrics->at(8)) : Json(nullptr)},
                {"external_bytes",metrics ? numeric(metrics->at(9)) : Json(nullptr)},
                {"array_buffers_bytes",metrics ? numeric(metrics->at(10)) : Json(nullptr)},
                {"cpu_pct",numeric(row[11])},{"pid",numeric(row[12])},{"detail",detail(row[13],db::as_text(row[4]).value())},
                {"sampled_at",numeric(row[5])},{"leak",leak(std::move(points),window,policy.at("threshold").get<double>())},
                {"spark",reduce_spark(std::move(rss))},{"cpu_spark",reduce_spark(std::move(cpu))},
                {"budget",budget(svc,numeric(row[6]),numeric(row[11]))}};
}

Json summary(db::Database& db, const Json& settings) {
    db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
    const auto latest = db.all(
        "SELECT ms.target_kind,ms.target_key,ms.service_instance_id,si.started_at,ms.source,ms.sampled_at,"
        "ms.rss_bytes,ms.heap_used_bytes,ms.heap_total_bytes,ms.external_bytes,ms.array_buffers_bytes,"
        "ms.cpu_pct,ms.pid,ms.detail FROM memory_samples ms "
        "LEFT JOIN service_instances si ON si.id=ms.service_instance_id "
        "JOIN (SELECT target_kind,target_key,source,MAX(sampled_at) AS max_at FROM memory_samples "
        "GROUP BY target_kind,target_key,source) latest ON latest.target_kind=ms.target_kind "
        "AND latest.target_key=ms.target_key AND latest.source=ms.source AND latest.max_at=ms.sampled_at");
    std::map<std::pair<std::string,std::string>,std::size_t> index;
    std::vector<Rows> groups;
    for (const auto& row : latest) {
        auto kind = db::as_text(row[0]).value();
        if (kind!="host" && kind!="service" && kind!="wsl") continue;
        auto [it,added] = index.emplace(std::make_pair(kind,db::as_text(row[1]).value()),groups.size());
        if (added) groups.emplace_back();
        groups[it->second].push_back(&row);
    }
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::vector<Json> cards;
    for (const auto& rows : groups) cards.push_back(card(db,settings,rows,now));
    db.exec("COMMIT");
    auto rank = [](const Json& c) {
        const auto& v = c.at("leak").at("verdict");
        return v=="leaking" ? 0 : v=="suspect" ? 1 : 2;
    };
    std::stable_sort(cards.begin(),cards.end(),[&](const Json& a,const Json& b) {
        if (rank(a)!=rank(b)) return rank(a)<rank(b);
        auto rss = [](const Json& c) {return c.at("rss_bytes").is_null() ? 0. : c.at("rss_bytes").get<double>();};
        return rss(a)>rss(b);
    });
    Json out{{"services",Json::array()},{"wsl",Json::array()},{"host",nullptr}};
    for (auto& c : cards) {
        if (c.at("target_kind")=="host") {
            if (out["host"].is_null()) out["host"]=std::move(c);
        } else {
            const char* group = c.at("target_kind")=="service" ? "services" : "wsl";
            out[group].push_back(std::move(c));
        }
    }
    return out;
}

// Read the collector's decision inputs at one SQLite snapshot. Do not use
// the overview cards: their source fallback and instance rules differ.
Json evaluate(db::Database& db, const Json& settings, std::int64_t now) {
    const auto& cfg = settings.at("evaluation");
    Json out = Json::array();
    if (!cfg.at("enabled").get<bool>()) return out;
    db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
    std::map<std::string,db::Row> running;
    for (const auto& row : db.all(
        "SELECT s.code,si.id,si.pid,si.started_at FROM services s "
        "JOIN service_instances si ON si.service_id=s.id WHERE s.is_active=1 AND si.state='running'"))
        running[std::get<std::string>(row[0])] = row;

    auto run = [&](bool cpu, const std::string& kind, const std::string& key, const std::string& source,
                   double window, double threshold, const db::Row* instance = nullptr) {
        if (!(window>0 && window<9e18 && threshold>0 && std::isfinite(threshold)))
            throw std::invalid_argument("invalid history policy");
        double since = static_cast<double>(now)-window;
        std::string sql = "SELECT sampled_at,rss_bytes,cpu_pct FROM memory_samples "
                          "WHERE target_kind=? AND target_key=? AND source=?";
        std::vector<db::Value> args{kind,key,source};
        Json id = nullptr;
        if (instance) {
            const auto& value = std::get<std::string>(instance->at(1));
            if (value.empty()) throw std::invalid_argument("missing instance");
            id = value;
            since = std::max(since,static_cast<double>(db::as_integer(instance->at(3)).value_or(0)));
            sql += " AND service_instance_id=?";
            args.emplace_back(value);
        }
        args.emplace_back(since);
        std::vector<memory::CpuPoint> usage;
        std::vector<memory::Point> rss;
        for (const auto& row : db.all(sql+" AND sampled_at>=? ORDER BY sampled_at ASC",args)) {
            const auto t = std::get<std::int64_t>(row[0]);
            if (t<0) throw std::invalid_argument("invalid sample time");
            if (cpu) {
                const auto n = numeric(row[2]);
                if (n.is_number()) usage.push_back({static_cast<double>(t),n.get<double>()});
            } else if (const auto n = std::get_if<std::int64_t>(&row[1])) {
                if (*n<0) throw std::invalid_argument("invalid RSS");
                rss.push_back({t,static_cast<memory::Bytes>(*n)});
            }
        }
        Json result;
        if (cpu) {
            const auto r = memory::detect_sustained_cpu(std::move(usage),
                {window,threshold,cfg.at("ratio").get<double>(),cfg.at("min").get<double>()});
            using enum memory::CpuVerdict;
            result = {{"verdict",r.verdict==high?"high":r.verdict==ok?"ok":"insufficient"},
                      {"highRatio",r.high_ratio},{"avgPct",r.avg_pct},{"maxPct",r.max_pct},
                      {"samples",r.samples},{"spanMs",r.span_ms}};
        } else {
            // Sample times are integer milliseconds, even for fractional windows.
            if (!rss.empty()) {
                const double start = static_cast<double>(rss.back().at)-window;
                std::erase_if(rss,[start](const auto& point){return static_cast<double>(point.at)<start;});
            }
            result = leak(std::move(rss),static_cast<std::int64_t>(std::ceil(window)),threshold);
        }
        out.push_back(Json{{"kind",kind},{"key",key},{"since",since},{"source",source},{"instance",id},
                           {"type",cpu?"cpu":"leak"},{"result",std::move(result)}});
    };
    for (const bool cpu : {false,true}) {
        if (cpu && !cfg.at("cpu").get<bool>()) continue;
        for (const auto& name : cfg.at("codes")) {
            const auto code = name.get<std::string>();
            const auto it = running.find(code);
            if (it==running.end()) continue;
            const auto& svc = settings.at("services").at(code);
            run(cpu,"service",code,svc.at("docker")==true?"docker":"process",
                svc.at(cpu?"cpu_ms":"leak_ms").get<double>(),svc.at(cpu?"cpu_pct":"threshold").get<double>(),&it->second);
        }
        const double window = cfg.at(cpu?"ms":"wsl_ms").get<double>();
        const double threshold = cpu ? cfg.at("pct").get<double>() : settings.at("wsl").at("threshold").get<double>();
        if (cpu) run(true,"host","host","host",window,threshold);
        if (!cfg.at("wsl").get<bool>()) continue;
        for (const auto& row : db.all("SELECT DISTINCT target_key FROM memory_samples "
                "WHERE target_kind='wsl' AND sampled_at>=?",{static_cast<double>(now)-window})) {
            const auto& key = std::get<std::string>(row[0]);
            if (!cpu || key!="vmmem") run(cpu,"wsl",key,"wsl",window,threshold);
        }
    }
    db.exec("COMMIT");
    return out;
}
} // namespace

std::optional<Json> MemorySummary::evaluate_history(const std::string& database, std::int64_t now_ms) const {
    if (!owner_ || now_ms<0) return std::nullopt;
    const auto snapshot = owner_->current(database);
    if (!snapshot || !snapshot->contains("evaluation")) return std::nullopt;
    try {
        db::Database db(database,db::Database::Mode::read_only);
        auto results = evaluate(db,*snapshot,now_ms);
        if (owner_->current(database)==snapshot) return results;
    } catch (const std::exception&) {
        // Never publish partial judgments after failure.
    }
    return std::nullopt;
}

void MemorySummary::publish(const Json& catalog) {
    if (owner_) throw std::logic_error("supervised summary is read only");
    auto settings = memory::SummaryCatalog::project(catalog);
    auto snapshot = std::make_shared<const Json>(std::move(settings));
    std::lock_guard lock(mutex_);
    settings_ = std::move(snapshot);
}

std::optional<LocalResponse> MemorySummary::read(const std::string& database, bool standalone) const {
    std::shared_ptr<const Json> snapshot;
    if (owner_) {
        snapshot = owner_->current(database);
    } else {
        std::lock_guard lock(mutex_);
        snapshot = settings_;
    }
    LocalResponse answer;
    if (!snapshot && !standalone && !owner_) return std::nullopt;
    if (snapshot) {
        try {
            db::Database db(database,db::Database::Mode::read_only);
            answer.body = lapilli::json::stringify(summary(db,*snapshot));
            // Reject refresh or shutdown racing the SQLite snapshot.
            if (!owner_ || owner_->current(database) == snapshot) return answer;
        } catch (const std::exception&) {
            // Do not expose the SQL, paths or values.
        }
    }
    answer.status = 503;
    answer.body = R"({"error":"observation_unavailable"})";
    return answer;
}
} // namespace excubitor::backend
