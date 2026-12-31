// Domain: shared-primitives
#pragma once
#include <string>
namespace excubitor::runtime_env {
inline std::string upper(std::string name) {
    for (char& c : name) if (c>='a' && c<='z') c=static_cast<char>(c-'a'+'A');
    return name;
}
// Operator policy stays outside both the public writer and runtime overrides.
inline bool authority(const std::string& name) {
    const auto key=upper(name);
    return key=="CONCORDIA_OWNER_DISCORD_IDS" || key.ends_with("_OWNER_IDS") ||
        key.ends_with("_ACCESS_ROLE") || key.ends_with("_ACCESS_POLICY") ||
        key.ends_with("_ALLOWED_IDS") || key.ends_with("_ADMIN_IDS");
}
inline bool reserved(const std::string& name) {
    const auto key=upper(name);
    for (const char* suffix : {"RELAY_TOKEN","SERVICE_TOKEN","SERVICE_AUTH_TOKEN","RELAY_ACCESS_TOKEN","SERVICE_ACCESS_TOKEN"})
        if (key==suffix || key.ends_with(std::string("_")+suffix)) return true;
    return false;
}
inline bool injectable(const std::string& name) {
    if (name.empty() || name.size()>128 || (name.front()>='0' && name.front()<='9') ||
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")!=name.npos) return false;
    const auto key=upper(name);
    for (const char* prefix : {"LD_","DYLD_","PYTHON","EXCUBITOR_","NODE_","VITE_EXCUBITOR_","BASH_","GIT_"})
        if (key.starts_with(prefix)) return false;
    return key!="PATH" && key!="HOME" && key!="ENV" && key!="SHELL" && key!="IFS" && key!="LUDIARS_ROOT";
}
}
