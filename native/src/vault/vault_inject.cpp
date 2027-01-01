// Domain: secrets
#include "vault/settings.hpp"
#include <algorithm>
#include "common/runtime_env.hpp"
#include "vault/vault_inject.hpp"
#include "secrets/cipher.hpp"
#include <lapilli/crypto.hpp>
#include <chrono>
#ifdef __linux__
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <stdexcept>

namespace excubitor::vault {

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

} // namespace

#ifdef __linux__
namespace {
bool env_name(const std::string& name) {
    return !name.empty() && name.size()<=128 && !(name[0]>='0' && name[0]<='9') &&
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")==name.npos;
}
void require(bool ok) {
    if (!ok) throw std::runtime_error("vault_authorization_unavailable");
}
struct Handle {
    int fd;
    ~Handle() { if (fd>=0) ::close(fd); }
};
constexpr size_t limit=64u<<20;
std::string snapshot(int dir) {
    Handle file{openat(dir,"vault.json",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)};
    struct stat st{};
    require(file.fd>=0 && !fstat(file.fd,&st) && S_ISREG(st.st_mode) && st.st_nlink==1 &&
            st.st_uid==geteuid() && !(st.st_mode&0022) && st.st_size>0 && st.st_size<=static_cast<off_t>(limit));
    std::string out;
    char block[8192];
    while (auto n=::read(file.fd,block,sizeof(block))) {
        require(n>0 && out.size()+n<=limit);
        out.append(block,static_cast<size_t>(n));
    }
    return out;
}
Json seal(const std::string& key,const std::string& aad,const std::string& value) {
    using namespace lapilli::crypto;
    auto iv=random_bytes(12);
    std::string tag;
    auto ct=secrets::aes_256_gcm_seal(key,iv,aad,value,tag);
    return {{"iv",base64_encode(iv)},{"ct",base64_encode(ct)},{"tag",base64_encode(tag)}};
}
}

// Only the supervisor may write. Serialize across cooperating processes and
// reject stale snapshots. A concurrent legacy writer must be stopped first.
class PeerCache {
    Vault& vault;
    Handle dir;
    std::string original;
    Json doc;
    const std::string code;
    const std::string marker;
    bool eligible=false;
    bool armed=false;

    void unchanged() const { require(snapshot(dir.fd)==original); }
    void commit(const std::function<void()>& revalidate = {}) {
        const auto data=doc.dump();
        require(data.size()<=limit);
        const auto tmp=".cache-"+lapilli::crypto::random_hex(16);
        Handle out{openat(dir.fd,tmp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600)};
        require(out.fd>=0);
        try {
            for (size_t pos=0;pos<data.size();) {
                const auto count=::write(out.fd,data.data()+pos,data.size()-pos);
                require(count>0);
                pos+=static_cast<size_t>(count);
            }
            require(!fchmod(out.fd,0600) && !fsync(out.fd));
            if (revalidate) revalidate();
            unchanged();
            require(!renameat(dir.fd,tmp.c_str(),dir.fd,"vault.json"));
            require(!fsync(dir.fd));
        } catch (...) { unlinkat(dir.fd,tmp.c_str(),0); throw; }
    }
    void finish() {
        if (armed) require(!unlinkat(dir.fd,marker.c_str(),0) && !fsync(dir.fd));
        armed=false;
    }
    void discard() {
        if (doc.contains("cache") && doc.at("cache").erase(code)) commit();
        finish();
    }
public:
    PeerCache(Vault& v,const std::string& service,const std::optional<std::string>& id,bool no_wait=false)
      : vault(v),dir{::open(v.dir_.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)},
        code(service),marker(".vault-pending-"+lapilli::crypto::sha256_hex(code)) {
        struct stat st{};
        require(dir.fd>=0 && !fstat(dir.fd,&st) && st.st_uid==geteuid() && !(st.st_mode&0022));
        require(!flock(dir.fd,no_wait ? LOCK_EX|LOCK_NB : LOCK_EX));
        original=snapshot(dir.fd);
        if (id) require(parse_vault(original).source_peer_id==id);
        doc=Json::parse(original);
    }
    Json resolve(const PeerSource& source,const std::string& id,bool fallback,
                 const std::set<std::string>& skip,const std::set<std::string>& ephemeral) {
        const auto site=vault.override_env_for(code,skip);
        if (site) require(site->missing.empty());
        auto overlay=[&](Json base) {
            if (site) for (const auto& [name,value]:site->env.items()) {
                require(env_name(name) && value.get_ref<const std::string&>().find('\0')==std::string::npos);
                base[name]=value;
            }
            return base;
        };
        unchanged();
        // A crash or a failed revocation write leaves a durable fence. Never
        // consume the old record again until fresh approval or deletion.
        if (doc.contains("cache") && doc.at("cache").contains(code)) {
            Handle flag{openat(dir.fd,marker.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600)};
            eligible=flag.fd>=0;
            require((eligible || errno==EEXIST) && !fsync(dir.fd));
            armed=true;
        }
        auto reply=source.fetch(id,code);
        unchanged();
        if (reply.verdict==Verdict::revoked) {
            discard();
            source.notice("cache-discarded",code,0);
            throw std::runtime_error("vault_authorization_revoked");
        }
        if (reply.verdict==Verdict::unbound) {
            discard();
            return overlay(Json::object());
        }
        if (reply.verdict==Verdict::outage) {
            if (!fallback) {
                discard();
                source.notice("fallback-disabled",code,0);
                throw std::runtime_error("vault_cache_fallback_disabled");
            }
            require(eligible);
            const auto& cache=doc.at("cache").at(code);
            Json env=Json::object();
            for (const auto& [name,value]:cache.at("env").items()) {
                require(env_name(name) && !ephemeral.contains(name) && !runtime_env::reserved(name));
                if (skip.contains(name)) continue;
                auto plain=open_value(vault.key_->get(),"cache:"+code+":"+name,value);
                require(plain.find('\0')==std::string::npos);
                env[name]=std::move(plain);
            }
            const auto fetched=cache.at("fetched_at").get<std::int64_t>();
            auto result=overlay(std::move(env));
            unchanged();
            finish();
            source.notice("cache-used",code,fetched);
            return result;
        }
        if (reply.verdict!=Verdict::approved) {
            if (eligible) finish();
            throw std::runtime_error("vault_authorization_unavailable");
        }
        // An authenticated positive response is not a revocation. If it is
        // incomplete, reject this launch and preserve a previously valid record.
        if (eligible && fallback) finish();
        const auto& body=reply.body;
        require(body.is_object() && body.contains("env") && body.at("env").is_object());
        const auto missing=body.value("missing",Json::array());
        const auto visibility=body.value("visibility",Json::object());
        require(missing.is_array() && visibility.is_object());
        for (const auto& v:visibility) require(v=="secret" || v=="shared");
        for (const auto& name:missing)
            require(name.is_string() && (skip.contains(name.get<std::string>()) || (site && site->env.contains(name.get<std::string>()))));
        Json sealed=Json::object(),labels=Json::object();
        for (const auto& [name,value]:body.at("env").items()) {
            require(env_name(name) && value.is_string() && value.get_ref<const std::string&>().find('\0')==std::string::npos);
            require(!ephemeral.contains(name) && !runtime_env::reserved(name));
            if (fallback) {
                sealed[name]=seal(vault.key_->get(),"cache:"+code+":"+name,value.get_ref<const std::string&>());
                labels[name]=visibility.value(name,"secret");
            }
        }
        auto result=overlay(body.at("env"));
        if (!fallback) discard();
        else {
            using namespace std::chrono;
            doc["cache"][code]={{"env",sealed},{"visibility",labels},
                {"fetched_at",duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count()}};
            commit();
            finish();
        }
        return result;
    }
    void bind_mode(const std::function<void()>& revalidate) {
        const std::string name="CONCORDIA_MODE";
        require(code=="concordia" && revalidate);
        auto unused=[&](const VaultDoc& existing) {
            require(!existing.entries.contains(name));
            for (const auto* lists:{&existing.bindings,&existing.overrides}) {
                require(!lists->contains(code));
                for (const auto& names:*lists)
                    require(std::find(names.begin(),names.end(),Json(name))==names.end());
            }
        };
        unused(parse_vault(original));
        const auto projects=vault.project_ids();
        auto check_sources=[&] {
            struct stat st{},locked{},live{};
            require(!fstat(dir.fd,&locked) && !lstat(vault.dir_.c_str(),&live) &&
                    live.st_dev==locked.st_dev && live.st_ino==locked.st_ino);
            require(!fstatat(dir.fd,"vault.key",&st,AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) &&
                    st.st_nlink==1 && st.st_uid==geteuid() && !(st.st_mode&0077));
            require(vault.project_ids()==projects);
            for (const auto& id:projects) unused(vault.project(id).read());
            revalidate();
        };
        check_sources();
        const auto& key=vault.key_->get();
        const auto stamp=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        doc["entries"][name]={{"sealed",seal(key,name,"org")},{"visibility","secret"},{"updated_at",stamp}};
        doc["bindings"][code]=Json::array({name});
        const auto checked=parse_vault(doc.dump());
        require(open_value(key,name,checked.entries.at(name).at("sealed"))=="org");
        commit([&] {
            check_sources();
            require(DataKey(vault.dir_).get()==key);
        });
    }

    void replace_private(const std::string& name,const std::string& source,const std::string& value,
                         long long revision,const std::function<void()>& consume,
                         const std::function<void()>& revalidate) {
        const auto parsed=parse_vault(original);
        require(!source.empty() && parsed.source_peer_id==source && revision>0 && consume && revalidate);
        // Never rewrite a document with duplicate names, including nested ones.
        require(lapilli::json::parse_strict(original)==doc);
        for (const auto* lists:{&parsed.bindings,&parsed.overrides}) {
            require(lists->contains(code));
            for (const auto& [target,names]:lists->items())
                require(std::count(names.begin(),names.end(),Json(name))==(target==code ? 1 : 0));
        }
        const auto& entry=doc.at("entries").at(name);
        require(parsed.entries.at(name).at("visibility")=="secret" &&
                (!entry.contains("secret") || entry.at("secret")==true) &&
                entry.at("updated_at").is_number_integer() && entry.at("updated_at")==revision);
        if (doc.contains("public_settings")) {
            const auto& settings=doc.at("public_settings");
            require(settings.is_object() && (!settings.contains(code) ||
                (settings.at(code).is_object() && !settings.at(code).contains(name))));
        }
        const auto projects=vault.project_ids();
        auto check_sources=[&] {
            struct stat st{},locked{},live{};
            require(!fstat(dir.fd,&locked) && !lstat(vault.dir_.c_str(),&live) &&
                    live.st_dev==locked.st_dev && live.st_ino==locked.st_ino);
            require(!fstatat(dir.fd,"vault.key",&st,AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) &&
                    st.st_nlink==1 && st.st_uid==geteuid() && !(st.st_mode&0077));
            require(vault.project_ids()==projects);
            for (const auto& id:projects) {
                const auto project=vault.project(id).read();
                require(!project.bindings.contains(code) && !project.overrides.contains(code));
            }
            revalidate();
        };
        check_sources();
        const auto& key=vault.key_->get();
        auto old=open_value(key,name,entry.at("sealed"));
        const bool changed=old!=value;
        lapilli::crypto::cleanse(old);
        require(changed);
        const auto stamp=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        require(stamp>revision);
        auto& next=doc["entries"][name];
        next["sealed"]=seal(key,name,value);
        next["updated_at"]=stamp;
        const auto checked=parse_vault(doc.dump());
        auto readback=open_value(key,name,checked.entries.at(name).at("sealed"));
        const bool match=readback==value;
        lapilli::crypto::cleanse(readback);
        require(match);
        // Receipt is consumed under the same nonblocking writer lock. A
        // subsequent I/O failure requires fresh authorization, never a retry.
        consume();
        commit([&] {
            check_sources();
            require(DataKey(vault.dir_).get()==key);
        });
    }

    Json settings(const std::function<Json(SettingsView&)>& fn) {
        const auto parsed=parse_vault(original);
        std::optional<VaultDoc> project;
        std::string project_id;
        auto bound_to=[&](const Json& bindings){return bindings.contains(code) && !bindings.at(code).empty();};
        for (const auto& id:vault.project_ids()) {
            auto candidate=vault.project(id).read();
            if (!bound_to(candidate.bindings)) continue;
            require(!project);
            project=std::move(candidate);
            project_id=id;
        }
        const bool peer=!bound_to(parsed.bindings) && !project && code!="cernere" && parsed.source_peer_id.has_value();
        const bool local_writer=!parsed.source_peer_id && !project && !bound_to(parsed.overrides);
        auto binds=[&](const Json& bindings,const std::string& name){
            return bound_to(bindings) && std::find(bindings.at(code).begin(),bindings.at(code).end(),Json(name))!=bindings.at(code).end();
        };
        const auto all=doc.value("public_settings",Json::object());
        auto saved=all.value(code,Json::object());
        bool changed=false;
        const auto metadata=[&](const std::string& name) {
            bool bound=false,other=false;
            for (const auto& [target,names]:parsed.bindings.items()) {
                if (std::find(names.begin(),names.end(),Json(name))==names.end()) continue;
                if (target==code) bound=true; else other=true;
            }
            const bool from_project=project && binds(project->bindings,name);
            const bool override=peer && binds(parsed.overrides,name);
            if (peer && !override) {
                // No network lookup or cache disclosure in the metadata path.
                return Json{{"source","peer"},{"registered",nullptr},{"bound",nullptr},{"decryptable",nullptr},
                            {"effective",nullptr},{"editable",false},{"revision",0}};
            }
            bound=bound || from_project || override;
            const auto& entries=from_project ? project->entries : parsed.entries;
            const bool stored=entries.contains(name);
            bool available=false;
            long long revision=0;
            if (stored && bound) {
                const auto& entry=entries.at(name);
                revision=entry.at("updated_at").get<long long>();
                if (entry.at("visibility")!="secret") other=true;
                try {
                    const auto aad=from_project ? vault.project(project_id).aad(name) : name;
                    auto plain=open_value(vault.key_->get(),aad,entry.at("sealed"));
                    available=plain.find_first_not_of(" \t\r\n")!=plain.npos && plain.find('\0')==plain.npos;
                    lapilli::crypto::cleanse(plain);
                } catch (...) {}
            }
            return Json{{"source",from_project?"project":override?"local-override":"local"},
                        {"bound",bound},{"registered",stored && (bound || !other)},{"decryptable",available},
                        {"effective",bound && available},{"revision",revision},
                        {"editable",local_writer && bound && !other && (!stored || available)}};
        };
        SettingsView view{saved,local_writer,metadata,[&](const std::string& name,const std::string& value,long long expected) {
            const auto state=metadata(name);
            require(!changed && state.at("editable")==true && state.at("revision")==expected &&
                    (state.at("registered")==false || expected>0));
            const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            require(now>expected);
            require(binds(parsed.bindings,name));
            doc["entries"][name]={{"sealed",seal(vault.key_->get(),name,value)},{"visibility","secret"},{"updated_at",now}};
            changed=true;
        }};
        auto reply=fn(view);
        if (view.public_values!=saved) {
            require(local_writer);
            doc["public_settings"][code]=view.public_values;
            changed=true;
        }
        if (changed) {
            (void)parse_vault(doc.dump());
            commit();
        }
        return reply;
    }
};

void bind_concordia_mode(Vault& shared,const std::function<void()>& revalidate) {
    PeerCache(shared,"concordia",std::nullopt,true).bind_mode(revalidate);
}

void replace_private_override(Vault& shared,const std::string& code,const std::string& name,
                              const std::string& source,const std::string& value,long long revision,
                              const std::function<void()>& consume,const std::function<void()>& revalidate) {
    PeerCache(shared,code,std::nullopt,true).replace_private(name,source,value,revision,consume,revalidate);
}

Json with_settings(Vault& shared,const std::string& code,const std::function<Json(SettingsView&)>& fn) {
    return PeerCache(shared,code,std::nullopt).settings(fn);
}
#endif

Json resolve_vault_env(const std::string& code, Vault& vault,const PeerSource* source,bool fallback,
                       const std::set<std::string>& skip, const std::set<std::string>& ephemeral) {
    if (auto local = vault.env_for(code,skip)) {
        if (!local->missing.empty())
            throw MissingValuesError("service " + code + " uses Vault values that are not set: " + joined(local->missing));
        return local->env;
    }
    if (code=="cernere") return Json::object(); // Never depend on a peer for Cr bootstrap keys.
    const auto id=vault.source_peer_id();
    if (!id) return Json::object();
    if (source && source->elsewhere && !id->empty()) {
        const Json given = source->elsewhere(*id, code, fallback);
        Json env = Json::object();
        for (const auto& [name, value] : given.items()) {
            // As with this site's own values: a credential made for each start is never one of them.
            if (!skip.contains(name) && !ephemeral.contains(name) && !runtime_env::reserved(name)) env[name] = value;
        }
        return env;
    }
#ifdef __linux__
    if (source && source->fetch && source->notice && !id->empty()) {
        try { return PeerCache(vault,code,*id).resolve(*source,*id,fallback,skip,ephemeral); }
        catch (const std::exception& ex) {
            const std::string_view msg=ex.what();
            if (msg=="vault_authorization_revoked" || msg=="vault_cache_fallback_disabled") throw;
        } catch (...) {}
        throw std::runtime_error("vault_authorization_unavailable");
    }
#endif
    throw std::runtime_error("vault_source_not_authorized");
}
} // namespace excubitor::vault
