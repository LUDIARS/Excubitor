// Domain: http-api
#pragma once
#include "backend/backup_stamp.hpp"
#include "backend/isolated_clusters.hpp"
#include <chrono>
#include <charconv>

namespace excubitor::backend {
// Dedicated immutable scope for already registered synthetic storage only.
// No reference to an admin, scheduler, decryption key or database connection.
struct BackupInventory {
    std::optional<vault::VaultDoc> shared;
    std::optional<Json> job_env;
    std::set<std::string> public_ids;
    std::set<std::string> public_errors;
    std::function<std::set<std::string>(const std::string&)> list;
    std::function<std::optional<std::string>(const std::string&)> read;
    std::function<bool()> drill_present;
};
using CurrentBackup=std::function<std::shared_ptr<const BackupInventory>()>;

namespace backup_detail {
inline std::optional<Json> retention(const Json& env) {
    constexpr auto field="PG_BACKUP_RETENTION_DAYS";
    if (!env.is_object() || (!env.empty() && (env.size()!=1 || !env.contains(field)))) return {};
    const auto raw=env.value(field,std::string{});
    unsigned days=3;
    if (!raw.empty()) {
        if (raw.front()=='0' || raw.find_first_not_of("0123456789")!=raw.npos)
            return Json{{"ok",false},{"error","PG_BACKUP_RETENTION_DAYS must be a positive whole number of days"}};
        if (std::from_chars(raw.data(),raw.data()+raw.size(),days).ec!=std::errc{}) return {};
    }
    // policy.ts in source order. Equal minima keep the first entry.
    struct Period { const char* db; const char* what; unsigned limit; };
    constexpr Period periods[]={
        {"concordia","message bodies (chat_messages, delegation prompts, subsidiary requests, ...)",30},
        {"concordia","session_events",30},{"concordia","cost_one_shot_calls.prompt",30},
        {"concordia","cost_one_shot_calls rows",180},{"concordia","platform IDs in metadata, privacy_erasure_log",180},
        {"revisor","settled review jobs",30},{"revisor","push handoff contents",30},
        {"revisor","pull request blobs (Anatomia, review reports)",90},
        {"revisor","pull request identifiers and bodies",180},{"revisor","pull request records, push handoff markers",365}};
    Json shortest,violations=Json::array();
    for (auto p:periods) {
        Json item={{"database",p.db},{"what",p.what},{"days",p.limit}};
        if (shortest.is_null() || p.limit<shortest.at("days").get<unsigned>()) shortest=item;
        if (p.limit<days) violations.push_back(item);
    }
    return Json{{"ok",violations.empty()},{"generationDays",days},{"shortest",shortest},{"violations",violations}};
}

inline std::optional<std::string> timestamp(const std::string& s) {
    if (!backup_schedule::parse_stamp(s)) return {};
    return s.substr(0,4)+"-"+s.substr(4,2)+"-"+s.substr(6,5)+":"+s.substr(11,2)+":"+s.substr(13,2)+".000Z";
}

inline std::optional<Json> status(const BackupInventory& v) {
    if (!v.shared || !v.shared->entries.is_object() || !v.job_env || !v.list || !v.read || !v.drill_present) return {};
    auto entries=Json::array();
    for (auto name:{"PG_BACKUP_ENCRYPTION_KEY","PG_BACKUP_ENCRYPTION_KEY_PREVIOUS","PG_LOCAL_BACKUP_READER_URL"}) {
        // Presence alone cannot establish truthiness or a current key ID.
        if (v.shared->entries.contains(name)) return {};
        entries.push_back(Json{{"name",name},{"set",false}});
    }
    auto policy=retention(*v.job_env);
    if (!policy || v.drill_present() || !v.list("restores").empty()) return {};
    const auto names=v.list("generations");
    auto generations=Json::array();
    for (auto it=names.rbegin();it!=names.rend();++it) {
        const auto time=timestamp(*it);
        if (!time) continue;
        const auto dir="generations/"+*it+"/";
        Json row={{"stamp",*it},{"createdAt",*time},{"state","incomplete"},{"keyId",nullptr},{"databases",Json::array()}};
        auto load=[&](const char* file)->Json{
            const auto bytes=v.read(dir+file);
            return bytes ? Json::parse(*bytes,nullptr,false) : Json(nullptr);
        };
        const auto m=load("manifest.json");
        if (!m.is_discarded() && !m.is_null()) {
            if (m.at("format")!=1 || m.at("stamp")!=*it || !m.at("databases").is_array()) return {};
            const auto id=m.at("keyId").get<std::string>();
            if (id.size()!=16 || id.find_first_not_of("0123456789abcdef")!=id.npos || !v.public_ids.contains(id)) return {};
            row["state"]="complete";
            row["keyId"]=id;
            std::set<std::string> seen;
            for (const auto& db:m.at("databases")) {
                const auto name=db.at("name").get<std::string>();
                const auto& bytes=db.at("bytes");
                if ((name!="concordia" && name!="revisor") || !seen.insert(name).second ||
                    !bytes.is_number_unsigned() || bytes.get<std::uint64_t>()>9007199254740991ULL) return {};
                row["databases"].push_back(Json{{"name",name},{"bytes",bytes}});
            }
        } else {
            const auto failed=load("failed.json");
            if (!failed.is_discarded() && !failed.is_null()) {
                const auto message=failed.at("error").get<std::string>();
                if (message.empty() || !v.public_errors.contains(message)) return {};
                row["state"]="failed";
                row["error"]=message;
            }
        }
        generations.push_back(std::move(row));
    }
    return Json{{"retention",*policy},{"entries",entries},{"keyId",nullptr},{"generations",generations},
                {"restores",Json::array()},{"lastDrill",nullptr}};
}
} // namespace backup_detail

inline RelayOptions isolated_backup(CurrentBackup current) {
    return isolated_inventory("/api/v1/pg-backup",std::move(current),backup_detail::status);
}
} // namespace excubitor::backend
