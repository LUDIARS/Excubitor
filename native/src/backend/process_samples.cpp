// Domain: http-api
#include "backend/process_samples.hpp"
#include "process/port_rules.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace excubitor::backend {
namespace {
using memory::Millis;
struct Tree {
    std::int64_t rss = 0;
    std::size_t count = 0;
    std::optional<double> cpu;
};

// The legacy collector subtracts aggregate CPU marks, including partial CPU
// coverage. The stricter per-PID continuity rules of memory::Series differ.
class Index {
    std::map<long long,const memory::Process*> rows_;
    std::map<long long,std::vector<long long>> children_;
public:
    explicit Index(const std::vector<memory::Process>& rows) {
        for (const auto& row : rows) {
            rows_[row.pid] = &row;
            if (row.pid!=row.parent) children_[row.parent].push_back(row.pid);
        }
    }
    Tree sum(long long root) const {
        Tree tree;
        std::vector<long long> stack{root};
        std::set<long long> seen;
        while (!stack.empty()) {
            const auto pid = stack.back();
            stack.pop_back();
            if (!seen.insert(pid).second || !rows_.contains(pid)) continue;
            const auto& row = *rows_.at(pid);
            if (!row.rss || *row.rss > static_cast<memory::Bytes>(std::numeric_limits<std::int64_t>::max()-tree.rss))
                throw std::invalid_argument("invalid process RSS");
            tree.rss += static_cast<std::int64_t>(*row.rss);
            ++tree.count;
            if (row.cpu_ms && std::isfinite(*row.cpu_ms) && *row.cpu_ms>=0)
                tree.cpu = tree.cpu.value_or(0) + *row.cpu_ms;
            if (auto it = children_.find(pid); it!=children_.end())
                stack.insert(stack.end(),it->second.begin(),it->second.end());
        }
        return tree;
    }
};

db::Value rate(CpuMarks& marks, const std::string& code, const std::string& instance,
               std::int64_t pid, Millis start, unsigned cores, std::optional<double> cpu) {
    if (!cpu || !std::isfinite(*cpu)) return {};
    db::Value result;
    if (const auto it=marks.find(code); it!=marks.end()) {
        const auto& prev = it->second;
        if (prev.instance==instance && prev.pid==pid && start>prev.at && *cpu>=prev.cpu_ms && cores) {
            const double pct = (*cpu-prev.cpu_ms)/(static_cast<double>(start-prev.at)*cores)*100;
            if (std::isfinite(pct)) result = std::round(std::clamp(pct,0.,100.)*10)/10;
        }
    }
    marks[code] = {instance,pid,start,*cpu};
    return result;
}
} // namespace

void store_process_samples(db::Database& db, const ProcessBatch& batch, Millis start,
                           Millis at, Millis keep, unsigned cores, CpuMarks& marks) {
    db.run("DELETE FROM memory_samples WHERE target_kind='service' AND source='process' AND sampled_at<?",
           {at-keep});
    if (batch.sampled_at<0 || batch.sampled_at>start || start-batch.sampled_at>150000) return;
    std::map<std::string,db::Row> running;
    for (const auto& row : db.all("SELECT s.code,si.id,si.pid FROM services s JOIN service_instances si "
                                  "ON si.service_id=s.id WHERE s.is_active=1 AND si.state='running'"))
        running[db::as_text(row[0]).value()] = row;
    const Index index(batch.rows);
    std::set<std::string> sampled;
    for (const auto& svc : batch.services) {
        if (!process::is_local_process_runtime(svc.at("runtime").get<std::string>()) ||
            (svc.contains("memory") && !svc.at("memory").value("enabled",true))) continue;
        const auto code = svc.at("code").get<std::string>();
        if (!running.contains(code) || !sampled.insert(code).second) continue;
        const auto& row = running.at(code);
        const auto pid = db::as_integer(row[2]);
        if (!pid || *pid<=0) continue;
        const auto instance = db::as_text(row[1]).value();
        const auto tree = index.sum(*pid);
        auto cpu = rate(marks,code,instance,*pid,start,cores,tree.cpu);
        auto detail = lapilli::json::stringify(lapilli::Json{{"procCount",tree.count}});
        db.run("INSERT INTO memory_samples(target_kind,target_key,service_instance_id,source,sampled_at,"
               "rss_bytes,cpu_pct,pid,detail) VALUES('service',?,?,'process',?,?,?,?,?)",
               {code,instance,at,tree.rss,cpu,*pid,detail});
    }
}
} // namespace excubitor::backend
