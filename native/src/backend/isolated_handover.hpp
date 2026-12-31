// Domain: http-api
#pragma once
#include "backend/writer_handover.hpp"
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <filesystem>
#include <thread>
#include <climits>
#include <sys/stat.h>
#include <lapilli/json.hpp>

namespace excubitor::backend {
// Private, inherited channels in the test namespace. No listener or service
// launch here. The harness owns both generations and is trusted to freeze respawn.
inline int isolated_handover(void (*schema)(const std::string&,bool)) {
    constexpr int control=3, identity=4;
    auto receive=[](int fd) {
        std::string line;
        while (line.size()<512) {
            pollfd p{fd,POLLIN,0};
            char c{};
            if (::poll(&p,1,2000)!=1 || ::recv(fd,&c,1,0)!=1) break;
            if (c=='\n') return line;
            line+=c;
        }
        throw std::runtime_error("handover channel unavailable");
    };
    auto send_line=[](int fd,std::string line) {
        line+='\n';
        if (::send(fd,line.data(),line.size(),MSG_NOSIGNAL)!=ssize_t(line.size()))
            throw std::runtime_error("handover channel unavailable");
    };
    namespace fs=std::filesystem;
    const auto root=fs::current_path();
    const auto file=root/"data/observation-fixture.sqlite";
    int reaper=0;
    struct statfs mount{};
    if (root.parent_path()!="/tmp" || !root.filename().string().starts_with("ex-native-test-") ||
        ::statfs(".",&mount)!=0 || mount.f_type!=TMPFS_MAGIC ||
        !fs::is_directory(fs::symlink_status(root/"data")) ||
        !fs::is_regular_file(fs::symlink_status(file)) || fs::hard_link_count(file)!=1 ||
        fs::exists(root/"data/excubitor.sqlite") ||
        ::prctl(PR_GET_CHILD_SUBREAPER,&reaper)!=0 || reaper!=1) return 2;
    const auto launch=lapilli::json::parse(receive(control));
    const auto pid=[&](const char* key) {
        const auto& value=launch.at(key);
        if (!value.is_number_integer() || value<=0 || value>INT_MAX) throw std::invalid_argument("pid");
        return value.get<pid_t>();
    };
    const auto parent=pid("supervisor"), child=pid("child");
    const auto token=launch.at("reservation").get<std::string>();
    if (token.size()!=32) return 2;
    WriterHandover gate(root.string(),parent,child,token,[&]() -> std::optional<lapilli::Json> {
        send_line(identity,"identity");
        auto h=lapilli::json::parse(receive(identity));
        struct stat st{};
        if (::stat(file.c_str(),&st)!=0 || h.at("dev")!=std::to_string(st.st_dev) ||
            h.at("ino")!=std::to_string(st.st_ino)) return {};
        return h;
    });
    send_line(control,"checked");
    if (receive(control)!="begin") return 2;
    for (int i=0;!gate.begin();++i) {
        if (i>=50) return 3;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    // HostCollector now holds the actual data lease and has validated the
    // application_id. Never start retention, catalog reload, HTTP or a Node child.
    schema(file.string(),false);
    const lapilli::Json monitor={{"enabled",true},{"interval_sec",10},{"retention_hours",48}};
    if (gate.poll(monitor,[]{return 30000;},[](auto){return HostReading{4096,1024,2,{},{}};})
        !=HostCollector::Result::stored) return 4;
    gate.drain();
    return gate.return_to_legacy([&] {
        send_line(control,"drained");
        if (receive(control)!="restored") throw std::runtime_error("rollback not confirmed");
    }) ? 0 : 4;
}
}
