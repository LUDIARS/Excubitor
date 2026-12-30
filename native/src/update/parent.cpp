// Domain: update
// Linux-only receiver for an independently signed, pre-positioned parent release.
// Nothing in the incoming order selects an executable, directory, socket or URL.
#include "local_control/client.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/http/client.hpp>
#include <archive.h>
#include <archive_entry.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

namespace excubitor::update {
namespace {
namespace fs=std::filesystem;
namespace lc=local_control;
using lapilli::Json;
using namespace std::chrono_literals;
#ifdef __aarch64__
constexpr auto platform="arm64";
constexpr int machine=183;
#elif defined(__x86_64__)
constexpr auto platform="x64";
constexpr int machine=62;
#else
#error "Unsupported release architecture"
#endif

void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}
struct File {
    int fd;
    ~File(){ if(fd>=0) close(fd); }
};
std::string read_file(const fs::path& path, std::size_t limit=16384) {
    File f{open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
    struct stat s{};
    check(f.fd>=0 && fstat(f.fd,&s)==0 && S_ISREG(s.st_mode) && s.st_size>0 &&
        static_cast<std::size_t>(s.st_size)<=limit,"invalid-input");
    std::string bytes(s.st_size,0);
    for (std::size_t n=0;n<bytes.size();) {
        auto got=read(f.fd,bytes.data()+n,bytes.size()-n);
        check(got>0,"short-read");
        n+=got;
    }
    return bytes;
}
void save(const fs::path& path, std::string_view bytes, int mode=0600) {
    File f{open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,mode)};
    check(f.fd>=0,"create");
    while (!bytes.empty()) {
        auto n=write(f.fd,bytes.data(),bytes.size());
        check(n>0,"write");
        bytes.remove_prefix(n);
    }
    check(fsync(f.fd)==0,"sync");
}
void sync_dir(const fs::path& path) {
    File dir{open(path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC)};
    check(dir.fd>=0 && fsync(dir.fd)==0,"directory-sync");
}
void replace_file(const fs::path& path, const Json& content) {
    const auto tmp=path.string()+"."+lc::random_uuid();
    save(tmp,content.dump());
    fs::rename(tmp,path);
    sync_dir(path.parent_path());
}
bool hex(const std::string& s, std::size_t n) {
    return s.size()==n && s.find_first_not_of("0123456789abcdef")==s.npos;
}
void verify(const std::string& pem,const std::string& order,const std::string& signature) {
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.data(),int(pem.size())),BIO_free);
    check(bool(bio),"key");
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(PEM_read_bio_PUBKEY(bio.get(),nullptr,nullptr,nullptr),EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    check(key && ctx && EVP_PKEY_is_a(key.get(),"ED25519") && signature.size()==64 &&
        EVP_DigestVerifyInit(ctx.get(),nullptr,nullptr,nullptr,key.get())==1 &&
        EVP_DigestVerify(ctx.get(),reinterpret_cast<const unsigned char*>(signature.data()),signature.size(),
            reinterpret_cast<const unsigned char*>(order.data()),order.size())==1,"signature");
}

// Extract no links, devices, owners, extended attributes, or caller-selected modes.
void unpack(const std::string& bytes,const fs::path& dir,const std::string& revision) {
    std::unique_ptr<archive,decltype(&archive_read_free)> reader(archive_read_new(),archive_read_free);
    auto a=reader.get();
    check(a && archive_read_support_filter_gzip(a)==ARCHIVE_OK && archive_read_support_format_tar(a)==ARCHIVE_OK &&
        archive_read_open_memory(a,bytes.data(),bytes.size())==ARCHIVE_OK,"archive");
    std::set<std::string> required{"concordia","concordia-cli","concordia-mcp","concordia-management-mcp","liblorica_contracts.so.0"};
    std::set<std::string> names;
    archive_entry* entry=nullptr;
    std::size_t total=0;
    int rc;
    while ((rc=archive_read_next_header(a,&entry))==ARCHIVE_OK) {
        check(archive_entry_pathname(entry) && !archive_entry_hardlink(entry) && !archive_entry_symlink(entry),"link");
        const std::string name=archive_entry_pathname(entry);
        const fs::path path(name);
        check(!path.is_absolute() && name.size()<512 && !name.empty() && names.size()<16000 &&
            names.insert(name).second && name.find('\\')==name.npos,"name");
        for (const auto& part:path) check(part!=".." && part!=".","traversal");
        const bool binary=required.erase(name)>0;
        check(binary || name.starts_with("web/"),"unexpected-component");
        if (archive_entry_filetype(entry)==AE_IFDIR && !binary) {
            fs::create_directories(dir/path);
            continue;
        }
        const auto size=archive_entry_size(entry);
        check(archive_entry_filetype(entry)==AE_IFREG && size>=0 && size<256*1024*1024 &&
            (total+=size)<512*1024*1024,"size");
        std::string data(size,0);
        check(archive_read_data(a,data.data(),data.size())==size,"truncated");
        if (binary) check(data.size()>=64 && data.starts_with("\177ELF\002\001") &&
            static_cast<unsigned char>(data[18])==machine && !data[19],"ELF");
        fs::create_directories((dir/path).parent_path());
        save(dir/path,data,binary?0700:0600);
    }
    check(rc==ARCHIVE_EOF && required.empty() && names.contains("web/index.html"),"incomplete");
    // Version metadata consumed by Ex's existing native service launcher. No package manager.
    save(dir/"package.json",Json{{"version",revision}}.dump());
    for(const auto& item:fs::recursive_directory_iterator(dir)) if(item.is_directory()) sync_dir(item.path());
    sync_dir(dir);
}

struct Parent {
    fs::path root;
    int port;
    std::string host;
    fs::path slot(const std::string& rev) const {
        check(hex(rev,40),"revision");
        return root/"releases"/rev;
    }
    std::string active() const {
        const auto dest=fs::read_symlink(root/"current");
        const auto rev=dest.filename().string();
        check(dest==fs::path("releases")/rev && fs::canonical(root/"current")==slot(rev) &&
            fs::is_regular_file(fs::symlink_status(slot(rev)/"concordia")),"current");
        return rev;
    }
    void select(const std::string& rev) const {
        check(fs::canonical(slot(rev))==slot(rev),"slot");
        const auto tmp=root/lc::random_uuid();
        fs::create_directory_symlink(fs::path("releases")/rev,tmp);
        fs::rename(tmp,root/"current");
        sync_dir(root);
    }
    int owner(const std::string& rev) const {
        lc::RequestInput req;
        req.action="status";
        req.target=lc::Target::service("concordia");
        const auto status=lc::request_local_control(req).at("payload");
        check(status.at("kind")=="service-status" && status.at("runtime")=="native" &&
            status.at("code")=="concordia","wrong-target");
        if(status.at("state")=="stopped" && status.at("running")==false) return 0;
        const int pid=status.at("pid").get<int>();
        check(pid>1 && status.at("state")=="running" && status.at("running")==true &&
            fs::read_symlink("/proc/"+std::to_string(pid)+"/exe")==slot(rev)/"concordia","wrong-owner");
        return pid;
    }
    bool listener(int pid) const {
        // Match the loopback socket inode to the supervised process before and after HTTP.
        std::ifstream sockets("/proc/net/tcp");
        std::string line, inode;
        char address[32];
        std::snprintf(address,sizeof(address),"0100007F:%04X",static_cast<unsigned>(port));
        while (std::getline(sockets,line)) {
            std::istringstream row(line);
            std::string field[10];
            for (auto& part:field) row>>part;
            if(field[1]!=address || field[3]!="0A") continue;
            if(!inode.empty()) return false;
            inode=field[9];
        }
        if(inode.empty()) return false;
        for (const auto& fd:fs::directory_iterator("/proc/"+std::to_string(pid)+"/fd")) {
            std::error_code ec;
            if(fs::read_symlink(fd,ec)=="socket:["+inode+"]") return true;
        }
        return false;
    }
    bool healthy(const std::string& rev) const {
        for(int n=0;n<60;++n) {
            auto pid=owner(rev);
            if (!pid) return false;
            try {
                if (!listener(pid)) { std::this_thread::sleep_for(150ms); continue; }
                lapilli::http::ClientRequest req;
                req.url="http://127.0.0.1:"+std::to_string(port)+"/v1/health";
                req.pinned_addresses=std::vector<std::string>{"127.0.0.1"};
                req.redirect=lapilli::http::RedirectMode::error;
                req.connect_timeout=req.timeout=500ms;
                req.max_body=65536;
                const auto response=lapilli::http::fetch(req);
                const auto h=response.json();
                return response.status==200 && h.at("mode")=="org" && h.at("runtime")=="native" &&
                    h.at("version")==rev && h.at("service")=="concordia" && h.at("ok")==true && owner(rev)==pid && listener(pid);
            } catch (const std::exception&) { std::this_thread::sleep_for(150ms); }
        }
        return false;
    }
    void control(const std::string& action) const {
        auto response=lc::request_service_units({lc::random_uuid(),"concordia",action,"parent-update",true},
            [](const Json&){});
        check(response.at("state")=="completed","control");
    }
    void finish(const Json& journal,const std::string& outcome) const {
        auto record=journal;
        record["outcome"]=outcome;
        replace_file(root/("done-"+journal.at("id").get<std::string>()),record);
        fs::remove(root/"pending");
        sync_dir(root);
        std::cout<<record.dump()<<std::endl;
    }
    void recover() const {
        const auto record=lapilli::json::parse(read_file(root/"pending"));
        const std::string old=record.at("from"), next=record.at("revision"), id=record.at("id");
        check(record.at("host")==host && hex(id,32) && hex(old,40) && hex(next,40),"journal");
        if (fs::exists(root/("done-"+id))) {
            fs::remove(root/"pending");
            sync_dir(root);
            return;
        }
        const auto current=active();
        check(current==old || current==next,"unexpected-release");
        if(current==next) {
            if(owner(next)) control("stop");
            check(!owner(next),"still-running");
            select(old);
        }
        if(!owner(old)) control("start");
        check(healthy(old),"rollback-health");
        finish(record,"rolled-back");
    }
    void apply(const Json& policy) const {
        check(!fs::exists(root/"pending"),"recovery-required");
        const auto incoming=root/"incoming";
        const auto bytes=read_file(incoming/"order.json");
        verify(read_file(root/"publisher.pem"),bytes,read_file(incoming/"order.sig"));
        const auto doc=lapilli::json::parse(bytes);
        check(doc.dump()==bytes && doc.size()==10 && doc.at("action")=="parent.update.v1" &&
            doc.at("host")==host && doc.at("service")=="concordia" && doc.at("platform")=="linux" &&
            doc.at("arch")==platform,"target");
        const std::string old=doc.at("from"),next=doc.at("revision"),id=doc.at("id"),digest=doc.at("sha256");
        const auto deadline=doc.at("expires").get<long long>();
        const auto now=std::time(nullptr);
        check(now<deadline && deadline<=now+900 && hex(id,32) && hex(next,40) && hex(digest,64) &&
            next!=old && !fs::exists(root/("done-"+id)),"expired-or-replayed");
        check(policy.at("revision")==next && policy.at("sha256")==digest && policy.at("from")==old &&
            old==active() && fs::canonical(root/"releases")==root/"releases","pin");
        const auto manifest=lapilli::json::parse(read_file(incoming/"MANIFEST.json"));
        check(manifest.at("revision")==next && manifest.at("sha256")==digest && manifest.at("service")=="concordia" &&
            manifest.at("arch")==platform && manifest.at("platform")=="linux" && manifest.at("web")==true,"manifest");
        const auto archive=read_file(incoming/"concordia.tar.gz",256<<20);
        check(lapilli::crypto::sha256_hex(archive)==digest,"digest");
        check(healthy(old),"before-health");
        check(!fs::exists(slot(next)),"slot-exists");
        const auto stage=root/"releases"/(".stage-"+lc::random_uuid());
        check(fs::create_directory(stage),"stage");
        try { unpack(archive,stage,next); }
        catch (...) { fs::remove_all(stage); throw; }
        check(active()==old && healthy(old) && std::time(nullptr)<deadline,"precondition");
        replace_file(root/"pending",doc);
        try {
            fs::rename(stage,slot(next));
            sync_dir(root/"releases");
            control("stop");
            check(!owner(old),"stop");
            select(next);
            control("start");
            check(healthy(next),"after-health");
        } catch (...) { recover(); throw; }
        finish(doc,"updated");
    }
};
} // namespace

int parent_update(const std::string& command) {
    try {
        const char* path=std::getenv("EXCUBITOR_PARENT_UPDATE_ROOT");
        check(path && *path,"disabled");
        const auto root=fs::canonical(path);
        struct stat st{};
        check(root==path && stat(path,&st)==0 && st.st_uid==geteuid() && !(st.st_mode&0077),"permissions");
        File guard{open((root/"lock").c_str(),O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_RDWR,0600)};
        check(guard.fd>=0 && flock(guard.fd,LOCK_EX|LOCK_NB)==0,"busy");
        const auto policy=lapilli::json::parse(read_file(root/"parent.json"));
        Parent parent{root,policy.at("port").get<int>(),policy.at("host").get<std::string>()};
        check(!parent.host.empty() && parent.port>0 && parent.port<65536 && policy.at("service")=="concordia","policy");
        if(command=="recover") parent.recover();
        else if(command=="apply") parent.apply(policy);
        else return 2;
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<"parent update refused or incomplete: "<<error.what()<<std::endl;
        return 1;
    }
}
} // namespace excubitor::update
