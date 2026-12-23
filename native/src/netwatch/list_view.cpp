#include "netwatch/list_view.hpp"

#include <algorithm>
#include <ctime>

namespace excubitor::netwatch {
namespace {

constexpr std::size_t kMostRows = 256;
constexpr std::size_t kMostBytes = 4096;

std::string clean(std::string value) {
    for (char& c : value) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    }
    if (value.size() <= kMostBytes) return value;
    std::size_t end = kMostBytes - 3;
    while (end > 0 && (static_cast<unsigned char>(value[end]) & 0xc0) == 0x80) --end;
    return value.substr(0, end) + "...";
}

std::string owner_label(const std::vector<TrafficOwner>& owners) {
    if (owners.empty()) return "?";
    const std::string name = owners[0].name.value_or("pid " + std::to_string(owners[0].pid));
    return owners.size() > 1 ? name + " +" + std::to_string(owners.size() - 1) : name;
}

std::string verdict(const AssessedDestination& item) {
    std::string out;
    for (const auto& reason : item.reasons) out += (out.empty() ? "" : "/") + std::string(reason == "direct-ip" ? "IP直接" : "許可外ポート");
    if (!out.empty()) return out;
    return item.destination.locality == "foreign" ? "国外" : "-";
}

std::string row_of(const AssessedDestination& item, const std::function<std::string(long long ms)>& format_time) {
    const Destination& destination = item.destination;
    const char* mark = !item.reasons.empty() || destination.locality == "foreign" ? "alert" : destination.locality == "unknown" ? "muted" : "normal";
    std::string remote = destination.remote.find(':') == std::string::npos ? destination.remote : "[" + destination.remote + "]";
    if (!destination.ports.empty()) remote += ":" + std::to_string(destination.ports[0]);
    std::string line = std::string("row\t") + mark;
    for (const auto& column : {verdict(item), destination.country.value_or("??"), owner_label(destination.owners),
                               destination.domains.empty() ? std::string("(ドメイン不明)") : destination.domains[0], remote, format_time(destination.last_seen_ms)}) {
        line += '\t' + clean(column);
    }
    return line;
}

} // namespace

std::string render_list_view(const NetwatchSnapshot& snapshot, std::size_t max_rows, bool include_public,
                             const std::function<std::string(long long ms)>& format_time) {
    std::vector<const AssessedDestination*> suspicious;
    std::vector<const AssessedDestination*> foreign;
    std::vector<const AssessedDestination*> others;
    std::size_t services = 0;
    std::size_t foreign_total = 0;
    for (const auto& item : snapshot.destinations) {
        if (item.destination.scope != Scope::public_net) continue;
        if (!item.services.empty()) {
            ++services;
            continue;
        }
        const bool abroad = item.destination.locality == "foreign";
        if (abroad) ++foreign_total;
        if (!item.reasons.empty()) suspicious.push_back(&item);
        else if (abroad) foreign.push_back(&item);
        else if (include_public) others.push_back(&item);
    }

    std::string status;
    if (snapshot.status.state != "running") {
        status = "capture " + snapshot.status.state + (snapshot.status.reason ? ": " + *snapshot.status.reason : "");
    } else {
        status = "怪しい " + std::to_string(suspicious.size()) + " 件 / 国外 " + std::to_string(foreign_total) + " 件 (サービス " + std::to_string(services) +
                 " 件を除外)";
        if (snapshot.public_observed > 0 && snapshot.public_without_country == snapshot.public_observed) {
            status += " / GeoIP 未設定? (国が 1 件も付いていない)";
        }
        const auto& attribution = snapshot.attribution;
        if (attribution.state == "failed" || attribution.state == "unsupported") status += " / 送信元不明 (" + attribution.reason.value_or(attribution.state) + ")";
    }

    std::string out = "TELA_LIST_VIEW 1\ntitle\tExcubitor 通信先\nstatus\t" + clean(status) + "\n";
    std::size_t rows = std::min(max_rows, kMostRows);
    for (const auto* group : {&suspicious, &foreign, &others}) {
        for (const auto* item : *group) {
            if (rows == 0) return out;
            out += row_of(*item, format_time) + "\n";
            --rows;
        }
    }
    return out;
}

std::string local_clock(long long ms) {
    const auto seconds = static_cast<std::time_t>(ms / 1000);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    const auto two = [](int value) { return (value < 10 ? "0" : "") + std::to_string(value); };
    return std::to_string(parts.tm_hour) + ":" + two(parts.tm_min) + ":" + two(parts.tm_sec);
}

} // namespace excubitor::netwatch
