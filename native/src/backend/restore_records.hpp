// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/local_inventory.hpp"
#include "backend/local_queue.hpp"
#include "backend/isolated_backup.hpp"
#include "backend/isolated_orphans.hpp"
#include <sys/file.h>

namespace excubitor::backend::local_inventory {
inline constexpr std::string_view restore_prefix="/api/v1/pg-backup/restore/";
inline bool restore_id(const std::string& id) {
    auto pos=id.rfind("_restore_");
    return pos!=id.npos && pos>0 && pos+23==id.size() &&
           id.substr(0,pos).find_first_not_of("abcdefghijklmnopqrstuvwxyz_")==id.npos &&
           id.substr(pos+9).find_first_not_of("0123456789")==id.npos;
}
inline Json record_scope(const std::string& file) {
    auto scope=env::get("EXCUBITOR_ISOLATED_BACKUP_METADATA");
    if(!scope || !local_queue::isolated(file)) return nullptr;
    return lapilli::json::parse(*scope,{16384,512,10});
}
inline Json checked_record(const Json& scope,const std::string& id,const std::string& raw) {
    const auto& fixed=scope.at("records").at(id);
    auto row=lapilli::json::parse(raw,{16384,512,10});
    if(!restore_id(id) || row.at("id")!=id || row.size()!=7 || row.at("state")!="restored" ||
       !row.at("countsMatched").is_boolean() || !row.at("steps").is_array() ||
       row.at("steps").empty() || row.at("steps").size()>2 ||
       !orphan_detail::instant(row.at("createdAt").get<std::string>()) ||
       !backup_detail::timestamp(row.at("generation").get<std::string>()))
        throw std::runtime_error("unsupported record");
    const auto db=row.at("database").get<std::string>();
    if((db!="revisor" && db!="concordia") || !id.starts_with(db+"_restore_"))
        throw std::runtime_error("record scope");
    auto canonical=row;
    bool pending=false;
    for(auto& step:canonical.at("steps")) {
        auto& done=step.at("doneAt");
        if(step.size()!=3 || !step.at("description").is_string() || !step.at("id").is_string() ||
           (!done.is_null() && (pending || !orphan_detail::instant(done.get<std::string>()))))
            throw std::runtime_error("bad step");
        pending=done.is_null();
        done=nullptr;
    }
    if(canonical!=fixed) throw std::runtime_error("record changed");
    return row;
}
inline LocalResponse record_error(int status,const char* code,const std::string& message) {
    return {status,"application/json",lapilli::json::stringify(Json{{"error",code},{"message",message}})};
}
inline LocalResponse mark_step(const LocalRequest& r,const std::string& root,const std::string& file,bool ready) {
    if(auto deny=browser_rejection(browser_gate(r,false))) return *deny;
    if(!r.verified_loopback || r.ambiguous || r.proxied) return local_error(403,"forbidden");
    auto closed=[] {return local_error(503,"restore_unavailable");};
    if(!ready || env::get("EXCUBITOR_PG_BACKUP_ROOT")!=root+"/pg-backup" ||
       env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault" ||
       env::get("EXCUBITOR_ISOLATED_RESTORE_STEP")!="1") return closed();
    if(r.method!="POST" || r.path!=r.target || !r.path.starts_with(restore_prefix) ||
       !r.path.ends_with("/step") || r.path.size()<=restore_prefix.size()+5) return local_error(400,"invalid_id");
    auto id=r.path.substr(restore_prefix.size(),r.path.size()-restore_prefix.size()-5);
    if(!restore_id(id)) return local_error(400,"invalid_id");
    std::string step;
    try {
        auto body=lapilli::json::parse(r.restore_body,{512,8,2});
        step=body.at("step").get<std::string>();
        if(body.size()!=1 || step.empty() || step.size()>64 ||
           step.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")!=step.npos)
            return local_error(400,"invalid_body");
    } catch(...) {return local_error(400,"invalid_body");}
    try {
        auto scope=record_scope(file);
        if(!scope.at("records").contains(id) || scope.at("write")!=id) return closed();
        Descriptor vault(confined(AT_FDCWD,"vault",true));
        Descriptor base(confined(AT_FDCWD,"pg-backup",true));
        Descriptor folder(confined(base.fd,"restores",true));
        Descriptor dir(::openat(folder.fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        struct statfs fs{};
        if(dir.fd<0 || ::fstatfs(dir.fd,&fs) || fs.f_type!=TMPFS_MAGIC) return closed();
        auto absent=[](int fd,const char* name){
            struct stat st{};
            return ::fstatat(fd,name,&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
        };
        auto safe=[&]{return absent(vault.fd,"vault.json") && absent(base.fd,"backup.lock");};
        if(!safe()) return closed();
        if(::flock(dir.fd,LOCK_EX|LOCK_NB)) {
            if(errno==EWOULDBLOCK) return record_error(409,"busy","another pg-backup operation is running");
            return closed();
        }
        const auto name=id+".json",tmp=name+".partial";
        const auto original=stamp(dir.fd,name);
        if(!original) return record_error(500,"failed","no restore "+id);
        auto row=checked_record(scope,id,*original);
        Json* selected=nullptr;
        std::string options,pending;
        for(auto& item:row.at("steps")) {
            const auto key=item.at("id").get<std::string>();
            if(!options.empty()) options+=", ";
            options+=key;
            if(key==step) selected=&item;
            if(!selected && pending.empty() && item.at("doneAt").is_null()) pending=key;
        }
        if(!selected) return record_error(500,"failed","unknown step: "+step+" (steps: "+options+")");
        if(!pending.empty()) return record_error(500,"failed","step "+pending+" comes first");
        auto& done=selected->at("doneAt");
        if(done.is_null()) done=journal::iso(Json{{"at",local_queue::now_ms()}},"at");
        const auto bytes=row.dump(2)+"\n";
        auto response=LocalResponse{200,"application/json",lapilli::json::stringify(row)};
        Descriptor out(::openat(dir.fd,tmp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
        if(out.fd<0) return closed();
        struct Pending {
            int fd; const char* name;
            ~Pending(){if(name) ::unlinkat(fd,name,0);}
        } cleanup{dir.fd,tmp.c_str()};
        if(::write(out.fd,bytes.data(),bytes.size())!=static_cast<ssize_t>(bytes.size()) ||
           ::fsync(out.fd) || !safe() || stamp(dir.fd,name)!=original ||
           ::renameat(dir.fd,tmp.c_str(),dir.fd,name.c_str())) return closed();
        cleanup.name=nullptr;
        return response;
    } catch(...) {return closed();}
}
}
#endif
