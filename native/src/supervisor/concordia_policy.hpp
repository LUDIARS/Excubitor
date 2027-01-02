// Domain: local-control
// The only configuration mutation allowed here installs or refreshes a single owner operation.
#pragma once
#ifdef __linux__
#include "supervisor/local_keys.hpp"
#include "supervisor/settings_auth.hpp"
#include <functional>

namespace excubitor::supervisor::settings {
inline Json mode_policy() {
    return {{"subjects",{{"owner",Json::array({"vault:manage"})}}},
            {"allow",{{"owner",{{binding,Json::array({"CONCORDIA_MODE"})}}}}},
            {"public",Json::object()},{"secrets",Json::array()}};
}
inline Json& section(Json& parent,const char* name) {
    if (!parent.contains(name)) parent[name]=Json::object();
    require(parent.at(name).is_object());
    return parent.at(name);
}
inline Json authorized_config(Json original,const Json& claims) {
    require(original.is_object() && (!original.contains("settingsSite") || original.at("settingsSite")==claims.at("site")));
    auto next=claims.at("runtimeIssuer");
    next["purpose"]=binding;
    next["issuedAt"]=claims.at("iat");
    auto& runtime=section(section(original,"serviceRuntimeConfigs"),"excubitor");
    if (runtime.contains("runtimeIssuer")) {
        const auto& old=runtime.at("runtimeIssuer");
        // Never adopt a general-purpose issuer, change keys or roll a revocation back.
        require(old.at("purpose")==binding && old.size()==5 &&
            old.at("keys")==next.at("keys") && old.at("revoked").is_array() &&
            date(old,"issuedAt")<date(next,"issuedAt") && date(old,"validUntil")<=date(next,"validUntil") &&
            original.at("settingsSite")==claims.at("site") &&
            original.at("settingsPolicy").at("concordia")==mode_policy());
        for (const auto& id:old.at("revoked")) require(has(next.at("revoked"),id.get<std::string>()));
    } else {
        const auto& policies=section(original,"settingsPolicy");
        require(!policies.contains("concordia"));
    }
    original["settingsSite"]=claims.at("site");
    original["settingsPolicy"]["concordia"]=mode_policy();
    original["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]=std::move(next);
    return original;
}

constexpr std::size_t max_config=16u<<20;
struct Snapshot {
    std::string bytes;
    dev_t dev{};
    ino_t ino{};
    bool operator==(const Snapshot&) const = default;
};
inline Snapshot snapshot(int directory,const std::string& name) {
    local_keys::Fd file(openat(directory,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
    if (file.value<0 && errno==ENOENT) return {};
    struct stat info{};
    require(file.value>=0 && !fstat(file.value,&info) && S_ISREG(info.st_mode) &&
        info.st_nlink==1 && info.st_uid==geteuid() && !(info.st_mode&0077) &&
        info.st_size>0 && static_cast<std::size_t>(info.st_size)<=max_config);
    Snapshot result{{},info.st_dev,info.st_ino};
    result.bytes.resize(static_cast<std::size_t>(info.st_size));
    for (std::size_t pos=0;pos<result.bytes.size();) {
        auto n=read(file.value,result.bytes.data()+pos,result.bytes.size()-pos);
        require(n>0);
        pos+=static_cast<std::size_t>(n);
    }
    return result;
}
inline void register_policy(const env::Reader& environment,secrets::ConfigStore& store,const Json& claims,
                            const std::function<void()>& revalidate) {
    const std::filesystem::path path(secrets::config_path(environment));
    const auto name=path.filename().string();
    require(path.is_absolute() && !name.empty() && name!="." && name!=".." &&
            name!="vault.json" && name!="vault-projects.json" && name!="master.key" && name!="vault.key" &&
            !name.ends_with(".initialized"));
    local_keys::Directory dir(path.parent_path(),false);
    dir.lock();
    const auto fd=dir.descriptor();
    const auto original=snapshot(fd,name);
    const auto& current=store.value();
    require(store.warnings().empty() && store.state() != secrets::ConfigState::legacy);
    secrets::MasterKeys keys(environment);
    if (environment.get("EXCUBITOR_MASTER_KEY").value_or("").empty())
        require(local_keys::Directory(secrets::master_key_dir(environment),false).available("master.key"));
    const auto& master=keys.current();
    if (original.bytes.empty()) require(current==Json::object());
    else {
        const auto blob=lapilli::json::parse(original.bytes);
        require(secrets::is_encrypted_blob(blob) && secrets::open_encrypted_blob(blob,master).value()==current);
    }
    const auto updated=authorized_config(current,claims);
    auto encrypted=secrets::seal_encrypted_blob(updated,master,lapilli::crypto::random_bytes(16),lapilli::crypto::random_bytes(12));
    const auto bytes=encrypted.dump();
    require(bytes.size()<=max_config && secrets::open_encrypted_blob(encrypted,master).value()==updated);
    const auto temp=".policy-"+lapilli::crypto::random_hex(16);
    local_keys::Fd out(openat(fd,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
    require(out.value>=0);
    try {
        for (std::size_t pos=0;pos<bytes.size();) {
            const auto n=write(out.value,bytes.data()+pos,bytes.size()-pos);
            require(n>0);
            pos+=static_cast<std::size_t>(n);
        }
        require(!fchmod(out.value,0600) && !fsync(out.value));
        revalidate();
        const auto locked=dir.info();
        const auto live=local_keys::Directory(path.parent_path(),false).info();
        require(locked.st_dev==live.st_dev && locked.st_ino==live.st_ino &&
            secrets::MasterKeys(environment).current()==master && snapshot(fd,name)==original &&
            snapshot(fd,temp).bytes==bytes && date(claims.at("runtimeIssuer"),"validUntil")>now());
        require(!renameat2(fd,temp.c_str(),fd,name.c_str(),original.bytes.empty()?RENAME_NOREPLACE:0));
        require(!fsync(fd));
    } catch (...) {
        unlinkat(fd,temp.c_str(),0);
        throw;
    }
}
}
#endif
