// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/local_inventory.hpp"
#include "backend/isolated_backup.hpp"
#include <dirent.h>
#include "backend/restore_records.hpp"
namespace excubitor::backend::local_inventory {
inline std::set<std::string> names(int base,const std::string& child) {
    Descriptor dir(confined(base,child.c_str(),true));
    const int fd=::openat(dir.fd,".",O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    if(fd<0) throw std::runtime_error("directory unavailable");
    auto raw=::fdopendir(fd);
    if(!raw) {::close(fd);throw std::runtime_error("directory unavailable");}
    std::unique_ptr<DIR,int(*)(DIR*)> stream(raw,::closedir);
    std::set<std::string> result;
    for(;;) {
        errno=0;
        auto item=::readdir(stream.get());
        if(!item) {
            if(errno) throw std::runtime_error("listing failed");
            return result;
        }
        std::string name=item->d_name;
        if(name=="." || name=="..") continue;
        if(result.size()>=512) throw std::runtime_error("inventory too large");
        result.insert(name);
    }
}
inline std::optional<Json> backup(const std::string& root,const catalog::LoadedCatalog& loaded,const std::string& file={}) {
    if(env::get("EXCUBITOR_PG_BACKUP_ROOT")!=root+"/pg-backup" ||
       env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault" || !loaded.warnings.empty()) return {};
    Descriptor vault_dir(confined(AT_FDCWD,"vault",true));
    auto absent=[&] {
        struct stat st{};
        return ::fstatat(vault_dir.fd,"vault.json",&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
    };
    if(!absent()) return {};
    Descriptor base(confined(AT_FDCWD,"pg-backup",true));
    BackupInventory view;
    view.shared=vault::VaultDoc{};
    view.job_env=Json::object();
    bool found=false;
    for(const auto& service:loaded.catalog.at("services")) if(service.at("code")=="pg-backup") {
        if(found) return {};
        found=true;
        if(service.contains("env")) view.job_env=service.at("env");
    }
    auto scope=record_scope(file);
    auto files=names(base.fd,"restores");
    Json records=Json::array();
    if(!files.empty()) {
        Descriptor restores(confined(base.fd,"restores",true));
        Descriptor dir(::openat(restores.fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        if(dir.fd<0 || ::flock(dir.fd,LOCK_SH|LOCK_NB)) return {};
        for(const auto& name:files) {
            if(!name.ends_with(".json")) return {};
            const auto id=name.substr(0,name.size()-5);
            if(!scope.at("records").contains(id)) return {};
            records.push_back(checked_record(scope,id,stamp(dir.fd,name).value()));
        }
    }
    view.list=[&](const std::string& key){
        if(key=="restores") return std::set<std::string>{};
        return names(base.fd,key);
    };
    view.drill_present=[&]{return Descriptor(confined(base.fd,"last-drill.json")).fd>=0;};
    // Only exact, pre-approved public synthetic metadata. Never open dumps.
    view.read=[&](const std::string& key)->std::optional<std::string>{
        if(Descriptor(confined(base.fd,key.c_str())).fd<0) return {};
        const auto& approved=scope.at("files").at(key);
        auto raw=stamp(base.fd,key).value();
        if(lapilli::crypto::sha256_hex(raw)!=approved.get<std::string>()) throw std::runtime_error("metadata changed");
        auto metadata=lapilli::json::parse(raw,{16384,512,10});
        if(key.ends_with("/manifest.json")) view.public_ids.insert(metadata.at("keyId").get<std::string>());
        else view.public_errors.insert(metadata.at("error").get<std::string>());
        return raw;
    };
    auto before=view.list("generations");
    for(const auto& name:before) if(backup_detail::timestamp(name))
        (void)Descriptor(confined(base.fd,("generations/"+name).c_str(),true));
    auto result=backup_detail::status(view);
    if(!absent() || before!=view.list("generations") || view.drill_present() || files!=names(base.fd,"restores")) return {};
    if(result) (*result)["restores"]=std::move(records);
    return result;
}
}
#endif
