// Domain: http-api
#pragma once
// Linux lab only. Never accept a status document as a transferable exit record.
#include "backend/host_collector.hpp"
#include "db/sqlite.hpp"
#include <linux/magic.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <csignal>
#include <filesystem>

namespace excubitor::handover_lab {
namespace fs=std::filesystem;
using lapilli::Json;
inline fs::path sibling(const char* name) {
    return fs::read_symlink("/proc/self/exe").parent_path()/name;
}
inline Json identity(const fs::path& path,bool directory) {
    struct stat st{};
    if (::lstat(path.c_str(),&st) || st.st_uid!=::geteuid() ||
        (directory ? !S_ISDIR(st.st_mode) : (!S_ISREG(st.st_mode) || st.st_nlink!=1)))
        throw std::runtime_error("invalid lab object");
    return Json::array({st.st_dev,st.st_ino});
}
inline Json workspace() {
    const auto root=fs::current_path();
    struct statfs mount{};
    if (root.parent_path()!="/tmp" || !root.filename().string().starts_with("ex-native-test-") ||
        ::statfs(".",&mount) || mount.f_type!=TMPFS_MAGIC || fs::exists("data/excubitor.sqlite") ||
        fs::exists("linux-observation.fixture")) throw std::runtime_error("not isolated");
    return Json::array({identity(root,true),identity("data",true),identity("data/observation-fixture.sqlite",false)});
}
inline bool send_packet(int fd,const std::string& s) {
    return ::send(fd,s.data(),s.size(),MSG_NOSIGNAL)==ssize_t(s.size());
}
inline std::string packet(int fd) {
    pollfd p{fd,POLLIN,0};
    char buf[512];
    if (::poll(&p,1,3000)!=1 || p.revents!=POLLIN) throw std::runtime_error("channel lost");
    const auto n=::recv(fd,buf,sizeof(buf),MSG_TRUNC);
    if (n<=0 || n>=ssize_t(sizeof(buf))) throw std::runtime_error("invalid packet");
    return std::string(buf,n);
}
inline int receive_exit(void (*schema)(const std::string&,bool)) {
    constexpr int fd=3;
    ucred peer{};
    socklen_t len=sizeof(peer);
    if (::getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&len) || len!=sizeof(peer) ||
        peer.pid<=1 || peer.uid!=::geteuid() || ::prctl(PR_SET_PDEATHSIG,SIGTERM) ||
        ::getppid()!=peer.pid || !fs::equivalent("/proc/"+std::to_string(peer.pid)+"/exe",
                                               sibling("excubitor-supervisor"))) return 3;
    const auto receipt=lapilli::json::parse(packet(fd));
    if (receipt.at("recipient")!=::getpid() || receipt.at("workspace")!=workspace() ||
        receipt.at("issuer")!=peer.pid || receipt.at("exit")!=0) return 3;
    // Confirm the issuer is still present. The issuer consumes its single
    // exit before fork and can release only this child on this socket.
    if (!send_packet(fd,"armed") || packet(fd)!="commit" || ::getppid()!=peer.pid) return 3;
    backend::HostCollector writer(fs::current_path().string(),backend::HostCollector::Store::fixture);
    if (receipt.at("workspace")!=workspace() || ::getppid()!=peer.pid) return 3;
    schema(writer.path(),false);
    db::Database store(writer.path(),db::Database::Mode::read_only);
    const auto prior=db::as_integer(store.all("SELECT max(sampled_at) FROM memory_samples WHERE source='host'")[0][0]);
    if (!prior || *prior<0 || *prior>INT64_MAX-10000) return 4;
    const auto at=*prior+10000;
    const Json monitor={{"enabled",true},{"interval_sec",10},{"retention_hours",48}};
    const auto result=writer.poll(monitor,[at]{return at;},[](auto){
        return backend::HostReading{8192,1024,2,{},{}};
    });
    writer.stop();
    return result==backend::HostCollector::Result::stored ? 0 : 4;
}
}
