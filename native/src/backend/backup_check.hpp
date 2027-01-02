// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/local_backup.hpp"
#include "backend/backup_preview.hpp"
#include "backend/backup_format.hpp"

namespace excubitor::backend::local_inventory {
// Only pinned synthetic files on the same disposable volume. No key access,
// DB connection, destination path, restore command or successful drill record.
inline bool check_files(int base,const Json& files,const backup_selection::Selection& selected) {
    if (selected.outcome!=backup_selection::Outcome::selected || selected.databases.empty() ||
        !backup_detail::timestamp(selected.stamp)) return false;
    const auto prefix="generations/"+selected.stamp+"/";
    const auto manifest_path=prefix+"manifest.json";
    const auto& pin=files.at(manifest_path);
    const auto raw=stamp(base,manifest_path);
    if (!raw || pin!=lapilli::crypto::sha256_hex(*raw)) return false;
    const auto manifest=lapilli::json::parse(*raw,{16384,512,10});
    if (manifest.at("format")!=1 || manifest.at("stamp")!=selected.stamp ||
        !manifest.at("databases").is_array()) return false;
    for (const auto& db:selected.databases) {
        if (db!="concordia" && db!="revisor") return false;
        const auto name=db+".dump.enc",path=prefix+name;
        const auto& approved=files.at(path);
        const Json* match=nullptr;
        for (const auto& entry:manifest.at("databases")) {
            if (entry.at("name")!=db) continue;
            if (match) return false;
            match=&entry;
        }
        if (!match || match->at("file")!=name || !match->at("bytes").is_number_unsigned() ||
            !backup_format::counts(match->at("tables"),true) ||
            !approved.is_string() || match->at("sha256")!=approved) return false;
        // stamp() confines the open, rejects links, and caps reads at 16 KiB.
        auto bytes=stamp(base,path);
        if (!bytes || bytes->empty() || match->at("bytes")!=bytes->size() ||
            !backup_format::framed(*bytes,manifest.at("keyId").get<std::string>()) ||
            lapilli::crypto::sha256_hex(*bytes)!=approved.get<std::string>()) return false;
    }
    return true;
}

inline std::optional<backup_selection::Inspection> preflight(
    const std::string& root,const catalog::LoadedCatalog& loaded,const std::string& file,
    std::string_view target) {
    namespace bs=backup_selection;
    const bool drill=target=="drill";
    const bool expiry=target=="expiry";
    if (!expiry && !drill && target!="concordia" && target!="revisor") return {};
    try {
        const auto scope=record_scope(file);
        if (!scope.is_object() || !scope.at("files").is_object() ||
            env::get("EXCUBITOR_PG_BACKUP_ROOT")!=root+"/pg-backup" ||
            env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault") return {};
        Descriptor base(confined(AT_FDCWD,"pg-backup",true));
        Descriptor restores(confined(base.fd,"restores",true));
        Descriptor guard(::openat(restores.fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        struct statfs fs{};
        if (guard.fd<0 || ::fstatfs(base.fd,&fs) || fs.f_type!=TMPFS_MAGIC ||
            ::flock(guard.fd,LOCK_SH|LOCK_NB)) return {};
        auto stable=[&]{
            struct stat st{};
            return ::fstatat(base.fd,"backup.lock",&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
        };
        if (!stable()) return {};
        auto snapshot=backup(root,loaded,file);
        if (!snapshot) return {};
        bs::Inspection result;
        if (expiry) {
            auto report=bs::preview(*snapshot,std::chrono::floor<std::chrono::milliseconds>(
                std::chrono::system_clock::now()));
            if (!report) return {};
            result=std::move(*report);
        } else {
            const auto body=drill?Json::object():Json{{"database",std::string(target)}};
            auto pick=bs::select(drill?bs::Purpose::drill:bs::Purpose::restore,body,snapshot->at("generations"));
            if (pick.outcome!=bs::Outcome::selected || !check_files(base.fd,scope.at("files"),pick)) return {};
            result=std::move(pick);
        }
        Descriptor again(confined(AT_FDCWD,"pg-backup",true));
        struct stat first{},last{};
        if (::fstat(base.fd,&first) || ::fstat(again.fd,&last) ||
            first.st_dev!=last.st_dev || first.st_ino!=last.st_ino ||
            (!expiry && !check_files(again.fd,scope.at("files"),std::get<bs::Selection>(result))) ||
            backup(root,loaded,file)!=snapshot || record_scope(file)!=scope || !stable()) return {};
        return result;
    } catch (const std::exception&) { return {}; }
}
} // namespace excubitor::backend::local_inventory
#endif
