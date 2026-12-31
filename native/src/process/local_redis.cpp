// Domain: service-startup
#include "common/local_redis.hpp"
#include <stdexcept>
#ifdef __linux__
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace excubitor::local_redis {
#ifdef __linux__
namespace {
namespace fs=std::filesystem;
struct Socket {
    int fd;
    ~Socket() { if (fd>=0) close(fd); }
};
bool private_dir(const fs::path& path) {
    struct stat st{};
    return path.is_absolute() && fs::canonical(path)==path && stat(path.c_str(),&st)==0 &&
           st.st_uid==geteuid() && S_ISDIR(st.st_mode) && (st.st_mode&0777)==0700;
}
}
#endif

void check_start(const lapilli::Json& service,bool check_port) {
#ifdef __linux__
    const fs::path cwd=service.at("cwd").get<std::string>();
    const fs::path exe=service.at("exec").get<std::string>();
    const auto owner=cwd.parent_path();
    struct stat st{};
    if (geteuid()==0 || service.at("runtime")!="native" || cwd.filename()!="state" ||
        exe!=owner/"bin"/"redis-server" || !private_dir(owner) || !private_dir(cwd) ||
        !private_dir(owner/"bin") || lstat(exe.c_str(),&st)!=0 || !S_ISREG(st.st_mode) ||
        st.st_uid!=geteuid() || st.st_nlink!=1 || (st.st_mode&07077)!=0 || !(st.st_mode&S_IXUSR) ||
        (cwd/"redis.sock").string().size()>=sizeof(sockaddr_un::sun_path))
        throw std::runtime_error("local Redis requires a private native installation");
    char magic[4]{};
    if (!std::ifstream(exe,std::ios::binary).read(magic,4) || std::string_view(magic,4)!="\177ELF")
        throw std::runtime_error("local Redis executable unavailable");
    for (const auto& entry:fs::directory_iterator(cwd)) {
        if (!check_port && entry.path().filename()=="redis.sock" && fs::is_socket(entry.symlink_status())) continue;
        throw std::runtime_error("local Redis requires an empty state directory");
    }
    if (!check_port) return;
    const auto port=service.at("port").get<int>();
    if (port<1 || port>65535) throw std::runtime_error("invalid local Redis port");
    Socket socket{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)};
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    addr.sin_port=htons(static_cast<unsigned short>(port));
    int reuse=1;
    if (socket.fd<0 || setsockopt(socket.fd,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse)) ||
        bind(socket.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) || listen(socket.fd,1))
        throw std::runtime_error("local Redis port unavailable");
#else
    (void)service; (void)check_port;
    throw std::runtime_error("local Redis is unavailable on this platform");
#endif
}

bool healthy(const lapilli::Json& service,long long pid) {
#ifdef __linux__
    try {
        const fs::path cwd=service.at("cwd").get<std::string>();
        const auto path=(cwd/"redis.sock").string();
        sockaddr_un addr{};
        if (pid<=0 || !private_dir(cwd) || path.size()>=sizeof(addr.sun_path)) return false;
        addr.sun_family=AF_UNIX;
        path.copy(addr.sun_path,path.size());
        Socket socket{::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0)};
        if (socket.fd<0 || connect(socket.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))) return false;
        ucred peer{};
        socklen_t size=sizeof(peer);
        if (getsockopt(socket.fd,SOL_SOCKET,SO_PEERCRED,&peer,&size) || peer.pid!=pid ||
            peer.uid!=geteuid()) return false;
        constexpr std::string_view ping="*1\r\n$4\r\nPING\r\n";
        if (send(socket.fd,ping.data(),ping.size(),MSG_NOSIGNAL)!=static_cast<ssize_t>(ping.size())) return false;
        pollfd wait{socket.fd,POLLIN,0};
        char reply[8]{};
        return poll(&wait,1,500)==1 && recv(socket.fd,reply,sizeof(reply),0)==7 &&
               std::string_view(reply,7)=="+PONG\r\n";
    } catch (...) { return false; }
#else
    (void)service; (void)pid;
    return false;
#endif
}
}
