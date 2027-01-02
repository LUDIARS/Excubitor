// Domain: http-api
#pragma once
#include <lapilli/json.hpp>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace excubitor::backup_format {
// Structural preflight only. GCM tags and archive contents require the restore owner.
inline bool framed(std::string_view data, std::string_view id) {
    constexpr std::string_view hex="0123456789abcdef";
    if (data.size()<53 || !data.starts_with("LDPGBK01") || id.size()!=16 ||
        data[23]!=0 || data.substr(28,4)!=std::string_view("\0\0\0\0",4)) return false;
    for (std::size_t i=0;i<8;++i) {
        const auto byte=static_cast<unsigned char>(data[8+i]);
        if (id[2*i]!=hex[byte>>4] || id[2*i+1]!=hex[byte&15]) return false;
    }
    auto be32=[](std::string_view bytes) {
        std::uint32_t n=0;
        for (char c:bytes.substr(0,4)) n=(n<<8)|static_cast<unsigned char>(c);
        return n;
    };
    const auto limit=be32(data.substr(24));
    if (!limit || limit>16*1024*1024) return false;
    data.remove_prefix(32);
    while (data.size()>=20) {
        const auto n=be32(data);
        if (!n || n>limit || n>data.size()-20) return false;
        data.remove_prefix(20+n);
        if (data.empty()) return true;
        if (n!=limit) return false;
    }
    return false;
}

// A null count in the snapshot marks an excluded table. The table must still
// exist after restore, with zero rows. Never accept missing or duplicate tables.
using Counts=std::map<std::string,std::uint64_t>;
inline std::optional<Counts> counts(const lapilli::Json& rows,bool snapshot) {
    if (!rows.is_array()) return {};
    Counts result;
    for (const auto& row:rows) {
        if (!row.is_object() || !row.contains("table") || !row.at("table").is_string() ||
            !row.contains("rows")) return {};
        const auto name=row.at("table").get<std::string>();
        const auto& n=row.at("rows");
        if (name.empty() || name.find('\0')!=std::string::npos ||
            (!(snapshot && n.is_null()) && !n.is_number_unsigned())) return {};
        const auto value=n.is_null()?0ULL:n.get<std::uint64_t>();
        if (value>9007199254740991ULL || !result.emplace(name,value).second) return {};
    }
    return result;
}

inline bool same_counts(const lapilli::Json& expected,const lapilli::Json& restored) {
    const auto want=counts(expected,true);
    return want && want==counts(restored,false);
}
}
