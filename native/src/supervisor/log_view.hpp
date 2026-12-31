// Domain: local-control
#pragma once
#ifdef __linux__
#include "local_control/log_view.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::supervisor::log_view {
using lapilli::Json;
struct File {
    int fd;
    explicit File(int value):fd(value) {}
    File(const File&)=delete;
    ~File(){ if (fd>=0) ::close(fd); }
};
inline bool same(const struct stat& a,const struct stat& b) {
    return a.st_dev==b.st_dev && a.st_ino==b.st_ino && a.st_size==b.st_size &&
        a.st_mtim.tv_sec==b.st_mtim.tv_sec && a.st_mtim.tv_nsec==b.st_mtim.tv_nsec && b.st_nlink==1;
}
inline bool complete(int dir,const std::string& name,struct stat& before,Json& labels) {
    File file(openat(dir,name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
    if (file.fd<0 || fstat(file.fd,&before) || !S_ISREG(before.st_mode) || before.st_nlink!=1 ||
        before.st_uid!=geteuid() || before.st_size<0) return false;
    constexpr off_t window=1024*1024;
    const auto start=std::max<off_t>(0,before.st_size-window);
    std::string bytes(static_cast<std::size_t>(before.st_size-start),'\0');
    if (pread(file.fd,bytes.data(),bytes.size(),start)!=static_cast<ssize_t>(bytes.size())) return false;
    labels=Json::array();
    std::string_view block(bytes);
    auto end=block.rfind('\n');
    while (end!=block.npos && labels.size()<2000) {
        const auto previous=end==0?block.npos:block.rfind('\n',end-1);
        if (previous==block.npos && start) break;
        const auto begin=previous==block.npos?0:previous+1;
        auto line=block.substr(begin,end-begin);
        if (line.ends_with('\r')) line.remove_suffix(1);
        for (int i=1;i<=static_cast<int>(log::Literal::failed);++i) {
            if (line==log::literal_text(static_cast<log::Literal>(i))) { labels.push_back(i); break; }
        }
        end=previous;
    }
    return true;
}
inline std::optional<Json> snapshot(const std::string& root,const std::string& code) {
    if (!local_control::log_code(code)) return {};
    constexpr int flags=O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_DIRECTORY;
    File base(open(root.c_str(),flags));
    File data(openat(base.fd,"data",flags));
    File dir(openat(data.fd,"process-logs",flags));
    if (dir.fd<0) return {};
    Json result={{"kind","process-labels"},{"code",code}};
    const auto out=code+".out.log",err=code+".err.log";
    struct stat a{},b{},current{};
    if (!complete(dir.fd,out,a,result["stdout"]) || !complete(dir.fd,err,b,result["stderr"]) ||
        fstatat(dir.fd,out.c_str(),&current,AT_SYMLINK_NOFOLLOW) || !same(a,current) ||
        fstatat(dir.fd,err.c_str(),&current,AT_SYMLINK_NOFOLLOW) || !same(b,current)) return {};
    // No cross-stream ordering is implied by two independent append files.
    return result;
}
}
#endif
