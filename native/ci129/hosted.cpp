// Domain: test-environment
// Single-use GitHub-hosted Windows Server smoke. No credential or external endpoint.
#include "common/env.hpp"
#include "backend/test_process.hpp"
#include "local_control/client.hpp"
#include "supervisor/loopback_http.hpp"
#include "db/sqlite.hpp"
#include "support/cc_fixture.hpp"
#include <lapilli/fs.hpp>
#include <lapilli/crypto.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <windows.h>

namespace {
using namespace std::chrono_literals;
namespace fs=std::filesystem;
namespace lc=excubitor::local_control;
namespace sv=excubitor::supervisor;
namespace be=excubitor::backend;
using lapilli::Json;
void check(bool ok,const char* reason) { if (!ok) throw std::runtime_error(reason); }
void wait_for(auto fn,const char* reason) {
    for(int n=0;n<150;++n) {
        if (fn()) return;
        std::this_thread::sleep_for(100ms);
    }
    throw std::runtime_error(reason);
}
void put(const fs::path& p,const std::string& bytes) {
    std::ofstream out(p,std::ios::binary);
    out<<bytes;
    out.close();
    check(bool(out),"fixture write");
}
// The WMI-launched backend can outlive the supervisor Job. Retain a handle
// to the observed process, never terminate by a potentially recycled PID.
struct ObservedChild {
    HANDLE handle=nullptr;
    ObservedChild()=default;
    ObservedChild(const ObservedChild&)=delete;
    ObservedChild& operator=(const ObservedChild&)=delete;
    ~ObservedChild() { if (handle) CloseHandle(handle); }
    void observe(long long pid,const fs::path& image) {
        check(!handle && pid>0 && pid<=MAXDWORD,"child identity unavailable");
        handle=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,static_cast<DWORD>(pid));
        check(handle!=nullptr,"child query denied");
        std::wstring name(32768,L'\0');
        DWORD size=static_cast<DWORD>(name.size());
        check(QueryFullProcessImageNameW(handle,0,name.data(),&size)!=0,"child image unavailable");
        name.resize(size);
        check(fs::equivalent(fs::path(name),image) && WaitForSingleObject(handle,0)==WAIT_TIMEOUT,
              "unexpected child identity");
    }
    void exited() {
        check(handle && WaitForSingleObject(handle,10000)==WAIT_OBJECT_0,"child still running");
        CloseHandle(handle);
        handle=nullptr;
    }
};
void run(const fs::path& self) {
    const auto bin=self.parent_path();
    const auto root=fs::current_path()/"trial";
    auto name="ExLab"+lc::random_uuid();
    const auto endpoint=std::string(R"(\\.\pipe\)")+name;
    auto exe=bin/"excubitor-supervisor.exe";
    check(fs::create_directory(root),"fresh trial required");
    const auto demo=root/"ars"/"demo";
    fs::create_directories(demo);
    fs::create_directory(root/"home");
    fs::create_directory(root/"data");
    put(root/"excubitor.config.yaml","{}\n");
    auto path=[](const fs::path& p){return lapilli::fs::to_utf8(p);};
    Json item{{"code","demo"},{"name","Demo"},{"runtime","native"},{"cwd",path(demo)},
        {"exec",path(self)},{"exec_args",Json::array({"--sleep-fixture"})},
        {"autostart",false},{"restart_policy","no"}};
    put(demo/"excubitor.catalog.yaml",Json{{"services",Json::array({item})}}.dump());
    const auto port=be::pick_free_loopback_port();
    check(port!=0 && !sv::loopback_tcp_connect(port,200ms),"OS port");
    auto http=[&](const std::string& url) { return sv::loopback_get(port,url,3s); };
    auto ipc=[&](std::string action,bool service=false) {
        lc::RequestInput req;
        req.target=service?lc::Target::service("demo"):lc::Target::excubitor();
        req.action=action;
        lc::ClientOptions opts;
        opts.endpoint=endpoint;
        opts.timeout=10s;
        auto result=lc::request_local_control(req,opts);
        check(result.at("ok")==true,"IPC failed");
        return result.at("payload");
    };
    auto post=[&](std::string action,bool valid=true) {
        auto r=sv::loopback_request(port,"POST","/ui/service/demo/"+action,
            {{"Origin",valid?"http://127.0.0.1:"+std::to_string(port):"https://other.invalid"},
             {"Sec-Fetch-Site","same-origin"}},10s);
        check(r && r->status==(valid?200:403),"form status");
    };
    const auto submit=[&](std::string_view target,std::string_view type,const std::string& body,bool trusted,int expected=200,
                          std::string_view extra="") {
        boost::asio::ip::tcp::iostream stream;
        stream.expires_after(10s);
        stream.connect("127.0.0.1",std::to_string(port));
        check(bool(stream),"local connection");
        const auto host="127.0.0.1:"+std::to_string(port);
        stream<<"POST "<<target<<" HTTP/1.1\r\nHost: "<<host
              <<"\r\nOrigin: "<<(trusted?"http://"+host:"https://other.invalid")
              <<"\r\nSec-Fetch-Site: same-origin\r\nContent-Type: "<<type
              <<"\r\nAccept: application/json, text/event-stream"<<extra
              <<"\r\nConnection: close\r\nContent-Length: "<<body.size()<<"\r\n\r\n"<<body<<std::flush;
        const std::string raw{std::istreambuf_iterator<char>(stream),std::istreambuf_iterator<char>()};
        auto reply=sv::parse_http_response(raw,1u<<20);
        if (!reply || reply->status!=(trusted?expected:403))
            throw std::runtime_error("local POST "+std::string(target)+" status "+std::to_string(reply?reply->status:0));
        return reply->body;
    };
    check(fs::create_directory(root/"vault") && fs::create_directory(root/"keys"),"private storage");
    ObservedChild backend,service;
    long long owner=0, child=0;
    std::string id;
    auto close_supervisor=[&](be::TestProcess& sup) {
        check(GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT,static_cast<DWORD>(sup.pid()))!=0,"send break");
        const int code=sup.wait();
        std::cout<<"supervisor exit="<<code<<std::endl;
        check(code==0,"supervisor exit");
        check(!WaitNamedPipeW(excubitor::env::widen(endpoint).c_str(),100) &&
              GetLastError()==ERROR_FILE_NOT_FOUND,"pipe survived");
    };
    for (int cycle=1;cycle<=2;++cycle) {
        be::TestProcess sup;
        std::vector<std::string> args{"--service-name="+name,"--port="+std::to_string(port)};
        sup.start({path(exe),args,path(root),
            {{"EXCUBITOR_SERVICE_NAME",name},{"EXCUBITOR_CONTROL_ENDPOINT",endpoint},
             {"EXCUBITOR_VAULT_DIR",path(root/"vault")},{"EXCUBITOR_MASTER_KEY_DIR",path(root/"keys")},
             {"EXCUBITOR_PORT",std::to_string(port)},{"EXCUBITOR_CONFIG_PATH",path(root/"home"/"config.enc")},
             {"EXCUBITOR_ARS_ROOT",path(root/"ars")},{"EXCUBITOR_TRUSTED_FRAGMENT_REPOS",path(demo)},
             {"HOME",path(root/"home")},{"USERPROFILE",path(root/"home")},{"APPDATA",path(root/"home")},
             {"LOCALAPPDATA",path(root/"home")},{"TMP",path(root/"home")},{"TEMP",path(root/"home")}},true});
        try {
            wait_for([&]{try {return ipc("status").is_object();} catch(...) {return false;}},"IPC unavailable");
            if(ipc("status").at("state")=="stopped") ipc("start");
            long long backend_pid=0;
            wait_for([&]{
                auto r=http("/health");
                if (!r || !r->ok()) return false;
                const auto h=Json::parse(r->body);
                if (h.at("native_ready")!=true) return false;
                const auto status=ipc("status");
                if (status.at("state")!="running") return false;
                backend_pid=status.at("pid").get<long long>();
                check(backend_pid>0 && h.at("pid")==backend_pid,"ready identity mismatch");
                return true;
            },"health and IPC");
            wait_for([&]{auto r=http("/");return r && r->ok() && r->body.find("Demo")!=std::string::npos &&
                r->body.find("<script")==std::string::npos;},"HTML");
            for(auto route:{"/viewer/","/viewer/apps/excubitor/","/viewer/apps/excubitor/snapshot","/api/v1/viewer/services"}) {
                auto r=http(route);
                check(r && (r->status==404 || r->status==501),"DMZ boundary");
            }
            auto listed=http("/api/v1/services");
            check(listed && listed->ok(),"services");
            auto rows=Json::parse(listed->body).at("services");
            check(rows.size()==1 && rows[0].at("code")=="demo","unexpected service");
            if(cycle==1) id=rows[0].at("id").get<std::string>();
            check(rows[0].at("id")==id,"identity changed");
            std::cout<<"cycle="<<cycle<<" supervisor="<<sup.pid()<<" backend="<<backend_pid
                     <<" ready, HTML, services, DMZ OK"<<std::endl;
            if(cycle==1) {
                post("start",false);
                owner=backend_pid;
                backend.observe(owner,bin/"excubitor-backend.exe");
                check(ipc("status",true).at("running")==false,"origin accepted");
                for (auto route:{"/api/v1/operations","/api/v1/federation/operations","/api/v1/peers/fixture/operations"})
                    submit(route,"application/json",R"({"target":{"kind":"service","code":"demo"},"action":"start"})",true,403);
                for (auto header:{"\r\nX-Excubitor-Workload: fixture/cc","\r\nAuthorization: Bearer invalid",
                                 "\r\nForwarded: for=unknown","\r\nX-Excubitor-Actor: cc:fixture/cc"}) {
                    submit("/api/v1/services/demo/control","application/json",R"({"action":"restart"})",true,403,header);
                    submit("/ui/service/demo/start","application/json","",true,403,header);
                }
                check(ipc("status",true).at("running")==false,"remote via admin socket");
                std::cout<<cycle<<" direct remote, forwarded and impersonated control denied"<<std::endl;
                using namespace excubitor::federation::cc_launch;
                lc::ClientOptions opts;
                opts.endpoint=endpoint;
                opts.timeout=10s;
                const auto ledger=path(root/"cc-proof.sqlite");
                long long pid=0;
                for (auto verb:{"start","restart"}) {
                    excubitor::test::SyntheticCc cc(verb);
                    {
                        excubitor::db::Database owner(ledger,true);
                        excubitor::db::ensure_excubitor_schema(owner);
                        check(cc.send(owner,opts)==Result::completed,"cc IPC completion");
                        if (pid) service.exited();
                    }
                    auto status=ipc("status",true);
                    check(status.at("running")==true && status.at("pid")!=pid,"cc child transition");
                    pid=status.at("pid").get<long long>();
                    service.observe(pid,self);
                    excubitor::db::Database reopened(ledger);
                    check(cc.send(reopened,opts)==Result::replay && ipc("status",true).at("pid")==pid,"cc replay");
                    const auto rows=reopened.all("SELECT payload FROM audit_log WHERE actor=? AND action=? AND target_id=? ORDER BY id",
                        {"cc:fixture/cc",std::string("cc.")+verb,std::string("demo")});
                    check(rows.size()==3,"cc audit count");
                    std::string operation;
                    std::size_t pos=0;
                    for (auto state:{"accepted","completed","replay"}) {
                        const auto record=Json::parse(std::get<std::string>(rows[pos++][0]));
                        if (operation.empty()) operation=record.at("operation_id").get<std::string>();
                        check(record.size()==2 && record.at("state")==state && record.at("operation_id")==operation,
                              "cc record mismatch");
                    }
                    std::cout<<"synthetic Cc "<<verb<<" real IPC pid="<<pid<<" replay denied, audit OK"<<std::endl;
                }
                child=pid;
                close_supervisor(sup);
                check(WaitForSingleObject(backend.handle,0)==WAIT_TIMEOUT &&
                      WaitForSingleObject(service.handle,0)==WAIT_TIMEOUT,"lost child on handoff");
                continue;
            }
            const auto adopted=ipc("status",true);
            check(backend_pid==owner && adopted.at("running")==true && adopted.at("pid")==child &&
                  WaitForSingleObject(service.handle,0)==WAIT_TIMEOUT &&
                  WaitForSingleObject(backend.handle,0)==WAIT_TIMEOUT,"owner identity changed");
            std::cout<<"same backend and service adopted, same catalog identity"<<std::endl;
            ipc("stop",true);
            service.exited();
            long long prior=0;
            for(const auto action:{"start","restart","stop"}) {
                post(action);
#ifdef _WIN32
                if (prior) service.exited();
#endif
                const auto status=ipc("status",true);
                const bool running=std::string_view(action)!="stop";
                check(status.at("running")==running,"state");
                excubitor::db::Database db(path(root/"data"/"excubitor.sqlite"),excubitor::db::Database::Mode::read_only);
                const auto live=db.all("SELECT pid FROM service_instances WHERE state='running'");
                check(live.size()==(running?1u:0u),"active rows");
                if(running) {
                    auto pid=status.at("pid").get<long long>();
                    check(pid>0 && prior!=pid && std::get<std::int64_t>(live[0][0])==pid,"process identity");
#ifdef _WIN32
                    service.observe(pid,self);
#endif
                    prior=pid;
                }
                check(std::get<std::string>(db.all("SELECT id FROM services WHERE code='demo'").at(0).at(0))==id,"database id");
                check(db.all("PRAGMA foreign_key_check").empty() &&
                    std::get<std::string>(db.all("PRAGMA integrity_check").at(0).at(0))=="ok","integrity");
                std::cout<<cycle<<" "<<action<<" IPC/DB OK"<<std::endl;
            }
            ipc("stop");
            backend.exited();
            std::cout<<cycle<<" observed backend and both service processes exited"<<std::endl;
            wait_for([&]{return !sv::loopback_tcp_connect(port,200ms);},"port busy");
        } catch (...) {
            try {ipc("stop",true);} catch(...) {}
            try {ipc("stop");} catch(...) {}
            throw;
        }
        close_supervisor(sup);
        check(fs::is_empty(root/"vault") && fs::is_empty(root/"keys"),"unexpected credentials");
        check(!sv::loopback_tcp_connect(port,200ms),"listener survived");
    }
    std::cout<<"PASS named pipe and port closed, observed children exited"<<std::endl;
}
}
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    if (std::string_view(argv[1])=="--sleep-fixture") { std::this_thread::sleep_for(120s);return 0; }
    try {
        check(std::string_view(argv[1])=="--windows-hosted" &&
              excubitor::env::get("GITHUB_ACTIONS")=="true" &&
              excubitor::env::get("RUNNER_ENVIRONMENT")=="github-hosted" &&
              excubitor::env::get("GITHUB_REPOSITORY")=="LUDIARS/Excubitor" &&
              excubitor::env::get("GITHUB_REF")=="refs/heads/verify/windows-129-5008491","hosted CI only");
        DWORD console{};
        if (!GetConsoleProcessList(&console,1)) check(AllocConsole()!=FALSE,"console unavailable");
        check(!SearchPathW(nullptr,L"node.exe",nullptr,0,nullptr,nullptr),"Node on application path");
        std::wstring path(32768,L'\0');
        auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        check(n && n<path.size(),"image");
        path.resize(n);
        run(fs::canonical(path));
        return 0;
    } catch(const std::exception& e) { std::cerr<<"Hosted check failed: "<<e.what()<<std::endl;return 1; }
}
