// Domain: local-control
#pragma once
#ifdef __linux__
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::local_control {
// Additional check for private IPC only. SO_PEERCRED's uid is checked by the
// transport in both directions. Neither uid nor executable is an owner proof.
inline bool installed_peer(long long pid, const char* sibling) {
    if (pid<=0) return false;
    const auto expected=std::filesystem::read_symlink("/proc/self/exe").parent_path()/sibling;
    const auto remote="/proc/"+std::to_string(pid)+"/exe";
    struct stat local{},peer{};
    return !lstat(expected.c_str(),&local) && S_ISREG(local.st_mode) && !(local.st_mode&0022) &&
           (local.st_uid==0 || local.st_uid==geteuid()) && !stat(remote.c_str(),&peer) &&
           peer.st_dev==local.st_dev && peer.st_ino==local.st_ino;
}
}
#endif
