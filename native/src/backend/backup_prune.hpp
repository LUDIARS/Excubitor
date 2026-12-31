// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/backup_check.hpp"

namespace excubitor::backend::local_inventory {
// Only a disposable, empty generation explicitly granted by the fixture owner.
// The HTTP caller supplies neither a path nor a retention policy.
inline LocalResponse prune_empty(const LocalRequest& r,const std::string& root,const std::string& file,
                                 const catalog::LoadedCatalog& loaded,const std::function<bool()>& current) {
    auto unavailable=[] { return local_error(503,"prune_unavailable"); };
    if (auto deny=browser_rejection(browser_gate(r,false))) return *deny;
    if (!r.verified_loopback || r.proxied || r.ambiguous || r.method!="POST" ||
        r.target!=r.path || r.path!="/api/v1/pg-backup/prune" || r.has_body)
        return local_error(403,"forbidden");
    try {
        const auto scope=record_scope(file);
        const auto& grant=scope.at("pruneEmpty");
        const auto name=grant.at("stamp").get<std::string>();
        if (!backup_schedule::parse_stamp(name) || grant.size()!=3 ||
            !grant.at("device").is_number_unsigned() || !grant.at("inode").is_number_unsigned() ||
            env::get("EXCUBITOR_PG_BACKUP_ROOT")!=root+"/pg-backup" ||
            env::get("EXCUBITOR_PG_LOCAL_ROOT")!=root+"/pg-local" ||
            env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault") return unavailable();
        Descriptor base(confined(AT_FDCWD,"pg-backup",true));
        Descriptor folder(confined(base.fd,"restores",true));
        Descriptor guard(::openat(folder.fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        Descriptor generations(confined(base.fd,"generations",true));
        struct statfs fs{};
        if (guard.fd<0 || ::fstatfs(base.fd,&fs) || fs.f_type!=TMPFS_MAGIC) return unavailable();
        if (::flock(guard.fd,LOCK_EX|LOCK_NB)) {
            if (errno==EWOULDBLOCK) return record_error(409,"busy","another pg-backup operation is running");
            return unavailable();
        }
        auto same=[](int a,int b) {
            struct stat x{},y{};
            return !::fstat(a,&x) && !::fstat(b,&y) && x.st_dev==y.st_dev && x.st_ino==y.st_ino;
        };
        auto stable=[&] {
            Descriptor again(confined(AT_FDCWD,"pg-backup",true));
            Descriptor dirs(confined(again.fd,"generations",true));
            Descriptor records(confined(again.fd,"restores",true));
            struct stat lock{};
            return same(base.fd,again.fd) && same(dirs.fd,generations.fd) && same(records.fd,guard.fd) &&
                names(base.fd,"restores").empty() && names(AT_FDCWD,"pg-local").empty() &&
                names(AT_FDCWD,"vault").empty() && record_scope(file)==scope &&
                ::fstatat(base.fd,"backup.lock",&lock,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT && current();
        };
        if (!stable()) return unavailable();
        const auto snapshot=backup(root,loaded,file);
        if (!snapshot) return unavailable();
        const auto expiry=backup_selection::preview(*snapshot,
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
        if (!expiry) return unavailable();
        Json result={{"removed",Json::array()},{"failed",Json::array()},
                     {"droppedDatabases",Json::array()},{"previousKeyRemoved",false}};
        if (!expiry->candidates.empty()) {
            if (expiry->candidates.size()!=1 || !expiry->candidates.contains(name)) return unavailable();
            Descriptor target(confined(generations.fd,name.c_str(),true));
            struct stat st{};
            if (::fstat(target.fd,&st) || grant.at("device")!=st.st_dev || grant.at("inode")!=st.st_ino ||
                !names(generations.fd,name).empty()) return unavailable();
            result["removed"].push_back(name);
        }
        LocalResponse ok{200,"application/json",lapilli::json::stringify(result)};
        if (backup(root,loaded,file)!=snapshot || !stable()) return unavailable();
        if (!expiry->candidates.empty()) {
            struct stat st{};
            if (::fstatat(generations.fd,name.c_str(),&st,AT_SYMLINK_NOFOLLOW) || !S_ISDIR(st.st_mode) ||
                grant.at("device")!=st.st_dev || grant.at("inode")!=st.st_ino ||
                ::unlinkat(generations.fd,name.c_str(),AT_REMOVEDIR)) return unavailable();
        }
        return ok;
    } catch (const std::exception&) { return unavailable(); }
}
}
#endif
