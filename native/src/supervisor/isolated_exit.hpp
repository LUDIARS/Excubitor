// Domain: local-control
#pragma once
#include "backend/supervised_handover.hpp"
#include "backend/test_process.hpp"
#include "supervisor/excubitor_backend.hpp"
#include <sys/wait.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <atomic>
#include <utility>

namespace excubitor::handover_lab {
namespace sv=excubitor::supervisor;
inline bool isolated_network() {
    ifaddrs* list=nullptr;
    if (::getifaddrs(&list) || !list) return false;
    bool local=true;
    for (auto p=list;p;p=p->ifa_next) if (!(p->ifa_flags&IFF_LOOPBACK)) local=false;
    ::freeifaddrs(list);
    return local;
}

// Only a fresh controller and its one direct child. No adopt(), persisted
// last_exit_code, IPC reply or receipt file can mint this capability.
class DirectExit {
    std::optional<Json> area_;
public:
    DirectExit(const DirectExit&)=delete;
    explicit DirectExit(const Json& area) {
        sv::BackendLaunchConfig cfg;
        cfg.root_dir=fs::current_path().string();
        cfg.native_backend_path=sibling("excubitor-backend-fixture").string();
        cfg.port=backend::pick_free_loopback_port();
        cfg.stdout_path="/dev/null";
        cfg.stderr_path="/dev/null";
        auto deps=sv::default_backend_deps(cfg,sv::BackendProfile::isolated_collection);
        auto observed=std::make_shared<std::atomic<long long>>(0);
        deps.wait_exit=[observe=deps.wait_exit,observed](long long pid) {
            auto e=observe(pid);
            if (e.code==0 && !e.signal) observed->store(pid);
            return e;
        };
        deps.restart_base_delay=std::chrono::minutes(5);
        sv::ExcubitorBackendController controller(std::move(deps));
        const auto running=controller.start(); // includes real PID/token and collection readiness
        const auto stopped=controller.stop();
        if (running.at("state")!="running" || running.at("restart_count")!=0 ||
            observed->load()<=0 || running.at("pid")!=observed->load() ||
            stopped.at("state")!="stopped" || stopped.at("desired_state")!="stopped" ||
            stopped.at("last_exit_code")!=0 || !stopped.at("last_signal").is_null() ||
            stopped.at("restart_count")!=0 || area!=workspace()) return;
        area_=area;
    }

    int launch(std::string_view fault) {
        auto area=std::exchange(area_,std::nullopt);
        if (!area) return 5;
        const auto exe=sibling("excubitor-backend");
        int channel[2];
        if (::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,channel)) return 6;
        const auto pid=::fork();
        if (pid==0) {
            ::close(channel[0]);
            // The single exit is spent and queued before the new image runs.
            char first{};
            if (::recv(channel[1],&first,1,MSG_PEEK)!=1) ::_exit(3);
            if (fault=="workspace" && ::chdir("../ex-native-test-other")) ::_exit(6);
            if (::dup2(channel[1],3)!=3 || ::fcntl(3,F_SETFD,0)) ::_exit(6);
            ::execl(exe.c_str(),exe.c_str(),"--isolated-supervised-handover",nullptr);
            ::_exit(6);
        }
        ::close(channel[1]);
        if (pid<0) { ::close(channel[0]); return 6; }
        const int fd=channel[0];
        const Json receipt={{"recipient",fault=="recipient"?::getpid():pid},{"issuer",::getpid()},
                            {"exit",0},{"workspace",*area}};
        bool committed=false;
        try {
            if (send_packet(fd,receipt.dump()) && packet(fd)=="armed") {
                if (fault=="parent") {
                    if (::write(1,&pid,sizeof(pid))==sizeof(pid)) ::_exit(71);
                } else if (fault!="loss") committed=send_packet(fd,"commit");
            }
        } catch (...) {}
        if (!committed) ::shutdown(fd,SHUT_RDWR);
        int status{};
        pid_t result;
        do { result=::waitpid(pid,&status,0); } while (result<0 && errno==EINTR);
        ::close(fd);
        return result==pid && WIFEXITED(status) ? WEXITSTATUS(status) : 6;
    }
};
inline int run_lab(std::string_view mode) {
    if (mode!="clean" && mode!="workspace" && mode!="recipient" && mode!="loss" && mode!="parent") return 2;
    if (!isolated_network()) return 2;
    const auto area=workspace();
    {
        db::Database store("data/observation-fixture.sqlite",db::Database::Mode::read_only);
        if (db::as_integer(store.all("PRAGMA application_id")[0][0])!=0x45584631) return 2;
    }
    DirectExit proof(area);
    const int result=proof.launch(mode);
    if (proof.launch("clean")!=5) return 7;
    return result;
}
}
