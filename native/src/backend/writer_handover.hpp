// Domain: http-api
#pragma once
#if defined(__linux__) && defined(EXCUBITOR_WRITER_HANDOVER_TEST)
#include "backend/host_collector.hpp"
#include <sys/syscall.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>
#include <memory>
#include <mutex>

namespace excubitor::backend {
// Isolated coordinator owns the launch and is a child subreaper. No discovery
// by PID, port or pathname after a restart. A lost witness requires intervention.
class WriterHandover final {
    struct Witness {
        const pid_t pid;
        const int fd;
        explicit Witness(pid_t p) : pid(p), fd(p>0 ? int(::syscall(SYS_pidfd_open,p,0)) : -1) {}
        Witness(const Witness&)=delete;
        ~Witness() { if (fd>=0) ::close(fd); }
        bool live() const {
            pollfd p{fd,POLLIN,0};
            return fd>=0 && ::poll(&p,1,0)==0;
        }
        bool exited(bool consume) const {
            siginfo_t info{};
            return fd>=0 && ::waitid(P_PIDFD,fd,&info,WEXITED|WNOHANG|(consume?0:WNOWAIT))==0 &&
                   info.si_pid==pid && info.si_code==CLD_EXITED && info.si_status==0;
        }
    };
    Witness supervisor_, child_;
    const std::string root_;
    enum class Phase { blocked, pinned, native, stopped, returned };
    Phase phase_=Phase::blocked;
    std::mutex mutex_;
    std::unique_ptr<HostCollector> writer_;
public:
    // The private launch channel supplies both PIDs, never a user request.
    // Read identity only AFTER pinning. Neither a stale record nor health alone suffices.
    template<class Probe>
    WriterHandover(std::string root,pid_t supervisor,pid_t child,
                   const std::string& reservation,Probe probe)
        : supervisor_(supervisor), child_(child), root_(std::move(root)) {
        if (supervisor==child || reservation.empty() || !supervisor_.live() || !child_.live()) return;
        const auto h=probe();
        if (h && h->is_object() && h->contains("pid") && h->at("pid").is_number_integer() &&
            h->at("pid")==child && h->contains("instance_token") && h->at("instance_token")==reservation &&
            supervisor_.live() && child_.live()) phase_=Phase::pinned;
    }
    bool begin() {
        std::lock_guard lock(mutex_);
        if (phase_!=Phase::pinned || !supervisor_.exited(false) || !child_.exited(false)) return false;
        // Consume both exit records once. Failures after this point stay closed.
        phase_=Phase::blocked;
        if (!supervisor_.exited(true) || !child_.exited(true)) return false;
        writer_=std::make_unique<HostCollector>(root_,HostCollector::Store::fixture);
        phase_=Phase::native;
        return true;
    }
    template<class... Args> HostCollector::Result poll(Args&&... args) {
        std::lock_guard lock(mutex_);
        if (phase_!=Phase::native) return HostCollector::Result::failed;
        return writer_->poll(std::forward<Args>(args)...);
    }
    void drain() {
        std::lock_guard lock(mutex_);
        if (phase_!=Phase::native) return;
        writer_->stop();
        // Preserve its BackendLease without an unlock window through rollback.
        phase_=Phase::stopped;
    }
    // Keep the existing reservation across the supervised rollback launch.
    // No retry with stale evidence if the launch outcome is uncertain.
    template<class Launch> bool return_to_legacy(Launch launch) {
        std::lock_guard lock(mutex_);
        if (phase_!=Phase::stopped) return false;
        phase_=Phase::returned;
        launch();
        return true;
    }
};
}
#endif
