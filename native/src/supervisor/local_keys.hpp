// Domain: local-control
// Linux only. Called by the endpoint owner before the backend and service lifecycle.
#pragma once
#ifdef __linux__
#include "common/node_base64.hpp"
#include "db/sqlite.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "secrets/encrypted_blob.hpp"
#include "vault/vault.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <cerrno>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <filesystem>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::supervisor::local_keys {
namespace fs = std::filesystem;
namespace crypto = lapilli::crypto;
inline void check(bool ok) {
    if (!ok) throw std::runtime_error("local key unavailable");
}
struct Fd {
    int value=-1;
    explicit Fd(int fd=-1):value(fd) {}
    ~Fd() { if (value>=0) ::close(value); }
    Fd(const Fd&)=delete;
    Fd& operator=(const Fd&)=delete;
};
struct Clean {
    std::string value;
    ~Clean() { crypto::cleanse(value); }
};

inline bool present(const fs::path& path,bool directory=false) {
    struct stat st{};
    if (!::lstat(path.c_str(),&st)) {
        check(directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
        return true;
    }
    check(errno==ENOENT);
    return false;
}

// No followed symlinks, insecure ancestors, or creation through a foreign UID.
class Directory {
    Fd dir;
public:
    explicit Directory(const fs::path& path,bool create=true) {
        check(!path.empty());
        constexpr int flags=O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW;
        dir.value=::open("/",flags);
        check(dir.value>=0);
        const auto relative=fs::absolute(path).relative_path();
        for (const auto& part:relative) {
            if (part.empty() || part==".") continue;
            check(part!="..");
            int next=::openat(dir.value,part.c_str(),flags);
            if (create && next<0 && errno==ENOENT) {
                check(!::mkdirat(dir.value,part.c_str(),0700) || errno==EEXIST);
                check(!::fsync(dir.value));
                next=::openat(dir.value,part.c_str(),flags);
            }
            check(next>=0);
            ::close(dir.value);
            dir.value=next;
            const auto st=info();
            check((st.st_uid==0 || st.st_uid==geteuid()) &&
                  (!(st.st_mode&0022) || (st.st_uid==0 && (st.st_mode&S_ISVTX))));
        }
        const auto st=info();
        check(st.st_uid==geteuid() && !(st.st_mode&0022));
    }
    struct stat info() const {
        struct stat st{};
        check(!::fstat(dir.value,&st));
        return st;
    }
    int descriptor() const { return dir.value; }
    void lock() const { check(!::flock(dir.value,LOCK_EX|LOCK_NB)); }
    bool read(const std::string& name,Clean& out) const {
        Fd file(::openat(dir.value,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
        if (file.value<0 && errno==ENOENT) return false;
        struct stat st{};
        check(file.value>=0 && !::fstat(file.value,&st) && S_ISREG(st.st_mode) &&
              st.st_uid==geteuid() && !(st.st_mode&0077) && st.st_nlink==1 && st.st_size>0 && st.st_size<=256);
        out.value.resize(static_cast<size_t>(st.st_size));
        check(::read(file.value,out.value.data(),out.value.size())==st.st_size);
        return true;
    }
    void publish(const std::string& name,const std::string& bytes) const {
        const auto tmp=".key-"+crypto::random_hex(16);
        Fd file(::openat(dir.value,tmp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
        check(file.value>=0);
        try {
            check(!::fchmod(file.value,0600));
            for (size_t pos=0;pos<bytes.size();) {
                auto n=::write(file.value,bytes.data()+pos,bytes.size()-pos);
                check(n>0);
                pos+=static_cast<size_t>(n);
            }
            check(!::fsync(file.value));
            check(!::renameat2(dir.value,tmp.c_str(),dir.value,name.c_str(),RENAME_NOREPLACE));
        } catch (...) { ::unlinkat(dir.value,tmp.c_str(),0); throw; }
        check(!::fsync(dir.value));
    }
    bool available(const std::string& name) const {
        Clean stored,marker;
        const bool initialized=read(name+".initialized",marker);
        if (!read(name,stored)) {
            check(!initialized);
            return false;
        }
        Clean trimmed{lapilli::text::js_trim(stored.value)};
        Clean raw{node_base64::decode(trimmed.value)};
        Clean canonical{crypto::base64_encode(raw.value)};
        check(raw.value.size()==32 && canonical.value==trimmed.value);
        if (initialized) check(marker.value==crypto::sha256_hex(trimmed.value));
        return true;
    }
    void generate(const std::string& name) const {
        Clean raw{crypto::random_bytes(32)};
        Clean encoded{crypto::base64_encode(raw.value)};
        publish(name,encoded.value);
        publish(name+".initialized",crypto::sha256_hex(encoded.value));
        check(available(name));
    }
};

inline void prepare(const env::Reader& env,db::Database& db) {
    const char* stage="directory";
    try {
        const bool external=!env.get("EXCUBITOR_MASTER_KEY").value_or("").empty();
        const auto root=secrets::vault_dir(env);
        Directory vault_dir(root);
        vault_dir.lock();
        std::optional<Directory> master;
        if (!external) {
            master.emplace(secrets::master_key_dir(env));
            const auto a=master->info(), b=vault_dir.info();
            if (a.st_dev!=b.st_dev || a.st_ino!=b.st_ino) master->lock();
        }
        stage="master";
        const bool has_master=external || master->available("master.key");
        stage="vault-key";
        const bool has_dek=vault_dir.available("vault.key");
        stage="config";
        secrets::MasterKeys keys(env);
        if (present(secrets::config_path(env))) {
            check(has_master);
            secrets::ConfigStore config(env,keys);
            check(config.value().is_object() && config.warnings().empty());
        }
        // The legacy plaintext credentials never leave SQLite during this check.
        stage="peer";
        if (!has_master) check(db.all("SELECT 1 FROM remote_peers WHERE token<>'' OR cf_access_secret<>'' LIMIT 1").empty());
        for (const auto& row:db.all(
            "SELECT token FROM remote_peers WHERE ltrim(token,char(9,10,13,32)) LIKE '{%' "
            "UNION ALL SELECT cf_access_secret FROM remote_peers WHERE ltrim(cf_access_secret,char(9,10,13,32)) LIKE '{%'")) {
            const auto blob=lapilli::Json::parse(std::get<std::string>(row.at(0)));
            check(secrets::is_encrypted_blob(blob));
            auto value=secrets::open_encrypted_blob(blob,keys.current());
            if (!value) for (const auto& legacy:keys.legacy()) {
                value=secrets::open_encrypted_blob(blob,legacy);
                if (value) break;
            }
            check(value && value->is_string());
            crypto::cleanse(value->get_ref<std::string&>());
        }
        stage="vault-data";
        const bool has_inventory=present(fs::path(root)/"vault-projects.json");
        const bool projects=present(fs::path(root)/"vault-projects",true);
        (void)present(fs::path(root)/"vault.json");
        if (has_dek) vault::Vault(root).verify_encryption();
        else {
            check(!has_inventory && !projects);
            const auto doc=vault::read_vault((fs::path(root)/"vault.json").string());
            check(doc.entries.empty() && doc.cache.empty());
        }
        // Finish validating both stores before publishing either new key.
        stage="persist-master";
        if (!has_master) master->generate("master.key");
        stage="persist-vault";
        if (!has_dek) vault_dir.generate("vault.key");
    } catch (...) {
        throw std::runtime_error(std::string("local key initialization failed at ")+stage);
    }
}
} // namespace excubitor::supervisor::local_keys
#endif
