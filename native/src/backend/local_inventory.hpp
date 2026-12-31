// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/isolated_garnet.hpp"
#include "backend/isolated_local_postgres.hpp"
#include "common/env.hpp"

namespace excubitor::backend {
namespace local_inventory {
// Never follow a directory from the request or read a Vault file. The three
// explicit root overrides must refer to children of the private working root.
struct Descriptor {
    int fd;
    explicit Descriptor(int value):fd(value) {}
    ~Descriptor(){ if(fd>=0) ::close(fd); }
    Descriptor(const Descriptor&)=delete;
    Descriptor& operator=(const Descriptor&)=delete;
};
inline int confined(int dir,const char* name,bool directory=false,bool marker=false) {
    open_how flags{};
    flags.flags=O_CLOEXEC | (marker ? O_RDONLY|O_NONBLOCK : O_PATH) | (directory?O_DIRECTORY:0);
    flags.resolve=RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS|RESOLVE_NO_XDEV;
    const int fd=static_cast<int>(::syscall(SYS_openat2,dir,name,&flags,sizeof flags));
    if(fd<0) {
        if(!directory && errno==ENOENT) return -1;
        throw std::runtime_error("inventory inaccessible");
    }
    struct stat st{};
    if(::fstat(fd,&st) || st.st_uid!=::geteuid() || (st.st_mode&0022) ||
       (!directory && (!S_ISREG(st.st_mode) || st.st_nlink!=1))) {
        ::close(fd);
        throw std::runtime_error("inventory ownership");
    }
    return fd;
}
inline std::optional<std::string> stamp(int dir,const std::string& path) {
    Descriptor file(confined(dir,path.c_str(),false,true));
    if(file.fd<0) return {};
    std::string data;
    char buf[1024];
    for(;;) {
        const auto n=::read(file.fd,buf,sizeof buf);
        if(n<0 || data.size()+n>16384) throw std::runtime_error("invalid marker");
        if(n==0) return data;
        data.append(buf,static_cast<std::size_t>(n));
    }
}
inline std::optional<Json> project(const std::string& root,const std::string& path,
                                   const catalog::LoadedCatalog& catalog) {
    if(env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault") return {};
    Descriptor vault_dir(confined(AT_FDCWD,"vault",true));
    auto absent=[&] {
        struct stat st{};
        return ::fstatat(vault_dir.fd,"vault.json",&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
    };
    if(!absent()) return {};
    // readVault(missing) is emptyVault(). A present file requires authenticated
    // valuesOf() and is deliberately not interpreted here.
    ClusterInventory view{catalog,vault::VaultDoc{},nullptr};
    std::optional<Json> out;
    if(path=="/api/v1/test-clusters") out=cluster_status(view);
    else if(path=="/api/v1/local-postgres" && env::get("EXCUBITOR_PG_LOCAL_ROOT")==root+"/pg-local") {
        Descriptor pg(confined(AT_FDCWD,"pg-local",true));
        out=local_pg_status({view,std::make_shared<PgStatusRoot>(pg.fd)});
    } else if(path=="/api/v1/garnet-app" && env::get("EXCUBITOR_GARNET_APP_ROOT")==root+"/garnet-app") {
        Descriptor app(confined(AT_FDCWD,"garnet-app",true));
        out=garnet_status({view,[&](const std::string& file){return stamp(app.fd,file);},
            [&](const std::string& file){return Descriptor(confined(app.fd,file.c_str())).fd>=0;}});
    }
    Descriptor again(confined(AT_FDCWD,"vault",true));
    struct stat a{},b{};
    if(::fstat(vault_dir.fd,&a) || ::fstat(again.fd,&b) || a.st_dev!=b.st_dev || a.st_ino!=b.st_ino || !absent())
        return {};
    return out;
}
} // namespace local_inventory
} // namespace excubitor::backend
#endif
