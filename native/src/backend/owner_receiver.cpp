// Domain: local-control
// @spec spec/feature/concordia-owner-receiver.md
#include "backend/owner_receiver.hpp"
#include "backend/owner_page.hpp"
#include "common/env.hpp"
#include "local_control/settings.hpp"
#include "supervisor/settings_auth.hpp"
#include <lapilli/crypto.hpp>
#include <boost/beast/http.hpp>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <thread>

namespace excubitor::backend {
namespace {
using lapilli::Json;
namespace http=boost::beast::http;
namespace settings=excubitor::supervisor::settings;
using Clock=std::chrono::steady_clock;
void ensure(bool ok) { if (!ok) throw std::runtime_error("owner receiver refused"); }
struct Fd {
    int fd;
    explicit Fd(int n):fd(n){ensure(fd>=0);}
    Fd(const Fd&)=delete;
    ~Fd(){close(fd);}
};
std::string checked(const std::filesystem::path& dir,const char* name) {
    auto file=dir/name;
    struct stat st{};
    ensure(!lstat(file.c_str(),&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
        st.st_nlink==1 && !(st.st_mode&0077) && st.st_size>0 && st.st_size<=65536);
    return file.string();
}
void private_dir(const std::filesystem::path& dir) {
    ensure(dir.is_absolute() && dir==dir.lexically_normal() && dir.has_filename());
    std::filesystem::path current("/");
    struct stat st{};
    for (const auto& part:dir.relative_path()) {
        current/=part;
        ensure(!lstat(current.c_str(),&st) && S_ISDIR(st.st_mode) &&
            (st.st_uid==0 || st.st_uid==geteuid()) &&
            (!(st.st_mode&0022) || (st.st_uid==0 && (st.st_mode&S_ISVTX))));
    }
    ensure(st.st_uid==geteuid() && !(st.st_mode&0077));
}
std::string response(int status,const std::string& body,const std::string& nonce={}) {
    std::string headers=status==503?"HTTP/1.1 503 Service Unavailable\r\n":status==200?"HTTP/1.1 200 OK\r\n":"HTTP/1.1 403 Forbidden\r\n";
    headers+="Connection: close\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nContent-Security-Policy: "
        "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'; ";
    if (!nonce.empty()) headers+="connect-src 'self'; script-src 'nonce-"+nonce+"'; style-src 'nonce-"+nonce+
        "'\r\nContent-Type: text/html; charset=utf-8\r\n";
    else headers+="\r\nContent-Type: application/json\r\n";
    return headers+"Content-Length: "+std::to_string(body.size())+"\r\n\r\n"+body;
}
bool uuid(const std::string& value) {
    static const std::regex pattern("[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}");
    return value.size()==36 && std::regex_match(value,pattern);
}
}

struct OwnerReceiver::Impl {
    std::unique_ptr<SSL_CTX,decltype(&SSL_CTX_free)> tls{SSL_CTX_new(TLS_server_method()),SSL_CTX_free};
    Fd listener{socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0)};
    std::string socket_path,host,origin,cr,site,fingerprint;
    struct stat bound{};
    // One authenticated client, one unfinished ceremony. No grant or response cache.
    std::string flow,first;
    Clock::time_point deadline{};
    std::int64_t issued{},expires{};
    Json pin;
    std::jthread worker;

    explicit Impl(const std::string& dir) {
        private_dir(dir);
        pin=settings::anchor(env::process_reader());
        settings::check_key(Json{{"keys",settings::pinned_keys(pin)}},pin);
        site=pin.at("site").get<std::string>();
        std::ifstream input(checked(dir,"receiver.json"));
        const auto cfg=lapilli::json::parse(std::string(std::istreambuf_iterator<char>(input),{}),{2048,16,3});
        ensure(cfg.size()==3 && cfg.at("port").is_number_unsigned());
        auto port=cfg.at("port").get<std::uint64_t>();
        ensure(port>=1024 && port<=65535);
        host="127.0.0.1:"+std::to_string(port);
        origin="https://"+host;
        cr=cfg.at("crOrigin").get<std::string>();
        fingerprint=cfg.at("clientSha256").get<std::string>();
        ensure(cr.size()<=270 && std::regex_match(cr,std::regex(
            R"(^https://([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z]{2,63}(:[1-9][0-9]{0,4})?$)")) &&
            std::regex_match(fingerprint,std::regex("[0-9a-f]{64}")));
        if (auto at=cr.find(':',8);at!=cr.npos) {
            auto n=std::stoi(cr.substr(at+1));
            ensure(n!=443 && n<=65535);
        }
        ensure(tls && SSL_CTX_set_min_proto_version(tls.get(),TLS1_3_VERSION)==1);
        SSL_CTX_set_default_passwd_cb(tls.get(),[](char*,int,int,void*){return 0;});
        SSL_CTX_set_verify(tls.get(),SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,nullptr);
        SSL_CTX_set_session_cache_mode(tls.get(),SSL_SESS_CACHE_OFF);
        ensure(SSL_CTX_set_num_tickets(tls.get(),0)==1 &&
            SSL_CTX_load_verify_locations(tls.get(),checked(dir,"client-ca.pem").c_str(),nullptr)==1 &&
            SSL_CTX_use_certificate_chain_file(tls.get(),checked(dir,"server.pem").c_str())==1 &&
            X509_check_ip_asc(SSL_CTX_get0_certificate(tls.get()),"127.0.0.1",0)==1 &&
            SSL_CTX_use_PrivateKey_file(tls.get(),checked(dir,"server.key").c_str(),SSL_FILETYPE_PEM)==1 &&
            SSL_CTX_check_private_key(tls.get())==1);
        socket_path=dir+"/approval.sock";
        sockaddr_un addr{};
        addr.sun_family=AF_UNIX;
        ensure(socket_path.size()<sizeof(addr.sun_path));
        std::memcpy(addr.sun_path,socket_path.c_str(),socket_path.size()+1);
        ensure(!::bind(listener.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)));
        try {
            ensure(!lstat(socket_path.c_str(),&bound) && S_ISSOCK(bound.st_mode) &&
                   !chmod(socket_path.c_str(),0600) && !listen(listener.fd,4));
            worker=std::jthread([this](std::stop_token stop){serve(stop);});
        } catch (...) { cleanup();throw; }
    }
    void cleanup() {
        struct stat st{};
        if (!lstat(socket_path.c_str(),&st) && st.st_dev==bound.st_dev && st.st_ino==bound.st_ino)
            unlink(socket_path.c_str());
    }
    ~Impl() { worker.request_stop();worker.join();cleanup(); }

    std::string dispatch(const http::request<http::string_body>& r) {
        ensure(r.version()==11 && r.target()=="/approval" && r.count("host")==1 && r["host"]==host);
        for (const auto& h:r) {
            std::string name(h.name_string());
            for (auto& c:name) if(c>='A' && c<='Z') c=char(c+32);
            ensure(!name.starts_with("x-") && !name.starts_with("proxy-") && name!="forwarded" &&
                name!="cookie" && name!="upgrade" && name!="transfer-encoding" && name!="expect" &&
                name!="content-encoding" && r.count(h.name_string())==1);
        }
        if (r.method()==http::verb::get) {
            ensure(!r.count("origin") && !r.count("authorization") && r.body().empty() &&
                r["sec-fetch-site"]=="none" && r["sec-fetch-mode"]=="navigate" && r["sec-fetch-dest"]=="document");
            const auto nonce=lapilli::crypto::random_hex(20);
            return response(200,owner_page(nonce,cr,site,origin),nonce);
        }
        ensure(r.method()==http::verb::post && r["origin"]==origin && r["sec-fetch-site"]=="same-origin" &&
            r["sec-fetch-mode"]=="same-origin" && r["sec-fetch-dest"]=="empty" &&
            r["content-type"]=="application/json" && r.count("content-length")==1);
        auto grant=r["authorization"];
        ensure(grant.starts_with("Bearer v4.public.") && grant.size()<=8199);
        const auto data=lapilli::json::parse(r.body(),{512,16,2});
        const auto op=data.at("op").get<std::string>(),id=data.at("id").get<std::string>();
        const auto channel=data.at("flow").get<std::string>();
        ensure(uuid(channel) && uuid(id) && channel!=id &&
            r.body()==Json{{"op",op},{"site",site},{"flow",channel},{"id",id}}.dump());
        const bool initial=op==settings::approval;
        ensure(initial || (op==settings::binding && channel==flow && first!=id && Clock::now()<deadline));
        flow.clear();
        first.clear();
        // Check only the additional Cr #215 time bounds here. The supervisor still
        // performs authoritative verification against the current issuer and audit.
        const std::string token(grant.substr(7));
        auto keys=portus::parse_paseto_key_set(portus::Json::parse(Json{{"keys",settings::pinned_keys(pin)}}.dump()));
        portus::PasetoVerifyOptions options;
        options.now_ms=settings::now();
        options.audience="excubitor";
        auto envelope=portus::paseto_v4_public_verify(token,keys.keys.at(0).key,options).value();
        const auto claims=lapilli::json::parse(envelope.payload.dump());
        const auto start=settings::date(claims,"iat"),end=settings::date(claims,"exp");
        ensure(start>0 && start<=options.now_ms && end>options.now_ms && end-start<=120000);
        if (initial) ensure(settings::date(claims.at("runtimeIssuer"),"validUntil")==end);
        else ensure(start>=issued && end<=expires);
        // Existing transient IPC. Supervisor verifies backend PID, owner, pinned issuer,
        // purpose, site, scope, expiry, revocation, replay, and stopped-service state.
        const auto answer=local_control::service_settings({{"service","concordia"},{"op",op},{"token",token}});
        const Json expected=initial?Json{{"authorized",true}}:Json{{"saved",true},{"bound",true}};
        if (answer.at("status")!=200 || answer.at("result")!=expected) {
            if (answer.at("status")==503) return response(503,R"({"status":503})");
            return response(403,R"({"status":403})");
        }
        if (initial) {
            flow=channel;
            first=id;
            issued=start;
            expires=end;
            deadline=Clock::now()+std::chrono::seconds(120);
        }
        return response(200,Json{{"status",200},{"result",expected}}.dump());
    }

    void connection(int fd,std::stop_token stop) {
        ucred peer{};
        socklen_t length=sizeof(peer);
        ensure(!getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&length) && peer.uid==geteuid());
        std::unique_ptr<SSL,decltype(&SSL_free)> ssl(SSL_new(tls.get()),SSL_free);
        ensure(ssl && SSL_set_fd(ssl.get(),fd)==1);
        auto until=Clock::now()+std::chrono::seconds(4);
        auto io=[&](auto fn) {
            while (!stop.stop_requested() && Clock::now()<until) {
                ERR_clear_error();
                const int n=fn();
                if(n>0)return n;
                const int err=SSL_get_error(ssl.get(),n);
                ensure(err==SSL_ERROR_WANT_READ || err==SSL_ERROR_WANT_WRITE);
                pollfd item{fd,static_cast<short>(err==SSL_ERROR_WANT_READ?POLLIN:POLLOUT),0};
                ensure(poll(&item,1,100)>=0);
            }
            throw std::runtime_error("deadline");
        };
        io([&]{return SSL_accept(ssl.get());});
        auto cert=SSL_get0_peer_certificate(ssl.get());
        ensure(cert && SSL_get_verify_result(ssl.get())==X509_V_OK);
        std::string der(8192,'\0');
        auto p=reinterpret_cast<unsigned char*>(der.data());
        const auto size=i2d_X509(cert,nullptr);
        ensure(size>0 && size<=8192 && i2d_X509(cert,&p)==size);
        der.resize(size);
        ensure(lapilli::crypto::sha256_hex(der)==fingerprint);
        http::request_parser<http::string_body> parser;
        parser.header_limit(16384);
        parser.body_limit(512);
        parser.eager(true);
        std::array<char,17408> buf{};
        std::size_t used=0;
        while(!parser.is_done()) {
            ensure(used<buf.size());
            used+=io([&]{return SSL_read(ssl.get(),buf.data()+used,static_cast<int>(buf.size()-used));});
            boost::system::error_code ec;
            auto n=parser.put(boost::asio::buffer(buf.data(),used),ec);
            ensure(!ec || ec==http::error::need_more);
            used-=n;
            std::memmove(buf.data(),buf.data()+n,used);
        }
        ensure(!used && !stop.stop_requested());
        std::string reply;
        try {reply=dispatch(parser.get());}
        catch (...) {reply=response(403,R"({"status":403})");}
        until=Clock::now()+std::chrono::seconds(2);
        for(std::size_t pos=0;pos<reply.size();)
            pos+=io([&]{return SSL_write(ssl.get(),reply.data()+pos,static_cast<int>(reply.size()-pos));});
        SSL_shutdown(ssl.get());
    }
    void serve(std::stop_token stop) {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask,SIGPIPE);
        if(pthread_sigmask(SIG_BLOCK,&mask,nullptr))return;
        while(!stop.stop_requested()) {
            pollfd item{listener.fd,POLLIN,0};
            if(poll(&item,1,100)<=0)continue;
            try {
                Fd peer(accept4(listener.fd,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK));
                connection(peer.fd,stop);
            } catch (...) {} // Never log headers, client identity, payload or TLS details.
        }
    }
};
OwnerReceiver::OwnerReceiver(const std::string& dir):impl_(std::make_unique<Impl>(dir)) {}
OwnerReceiver::~OwnerReceiver()=default;
}
