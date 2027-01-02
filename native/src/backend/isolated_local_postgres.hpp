// Domain: http-api
#pragma once
#include "backend/isolated_clusters.hpp"
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>

namespace excubitor::backend {
// Linux isolation only. The grant owns an already confined directory descriptor.
// O_PATH checks presence without opening the binary or data for reading.
class PgStatusRoot {
    int fd_;
public:
    explicit PgStatusRoot(int root):fd_(::fcntl(root,F_DUPFD_CLOEXEC,0)) {
        if (fd_<0) throw std::runtime_error("missing root");
    }
    ~PgStatusRoot(){ ::close(fd_); }
    PgStatusRoot(const PgStatusRoot&)=delete;
    PgStatusRoot& operator=(const PgStatusRoot&)=delete;

    std::optional<bool> present(bool cluster) const {
        const char* path=cluster ? "data/PG_VERSION" : "bin/18.7-2/pgsql/bin/initdb.exe";
        open_how how{};
        how.flags=O_PATH|O_CLOEXEC;
        how.resolve=RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS|RESOLVE_NO_XDEV;
        const int fd=static_cast<int>(::syscall(SYS_openat2,fd_,path,&how,sizeof how));
        if (fd<0) {
            if (errno==ENOENT) return false;
            if (errno==EACCES || errno==EPERM) return {};
            throw std::runtime_error("unsafe path");
        }
        struct stat info{};
        const auto rc=::fstat(fd,&info);
        ::close(fd);
        if (rc || !S_ISREG(info.st_mode) || info.st_uid!=::geteuid() || info.st_nlink!=1)
            throw std::runtime_error("unsafe file");
        return true;
    }
};

struct PgStatusInventory {
    ClusterInventory data;
    std::shared_ptr<const PgStatusRoot> root;
};
using CurrentPgStatus=std::function<std::shared_ptr<const PgStatusInventory>()>;

inline std::optional<Json> local_pg_status(const PgStatusInventory& view) {
    if (!view.root) return {};
    const auto ports=inventory_ports(view.data,{{"pg-local",nullptr}});
    if (!ports) return {};
    auto entries=inventory_flags(view.data,{"PG_LOCAL_POSTGRES_PASSWORD",
        "PG_LOCAL_CONCORDIA_APP_PASSWORD","CONCORDIA_DATABASE_URL",
        "PG_LOCAL_REVISOR_APP_PASSWORD","REVISOR_DATABASE_URL",
        "PG_LOCAL_BACKUP_READER_PASSWORD","PG_LOCAL_BACKUP_READER_URL",
        "PG_LOCAL_DB_MAINTAINER_PASSWORD","PG_LOCAL_DB_MAINTAINER_URL"});
    if (!entries) return {};
    const auto installed=view.root->present(false);
    if (!installed) return {};
    const auto cluster=view.root->present(true);
    return Json{{"installed",*installed},{"cluster",cluster ? Json(*cluster) : Json(nullptr)},
                {"port",ports->at("pg-local")},{"entries",std::move(*entries)}};
}

inline RelayOptions isolated_local_pg(CurrentPgStatus current) {
    return isolated_inventory("/api/v1/local-postgres",std::move(current),local_pg_status);
}
} // namespace excubitor::backend
