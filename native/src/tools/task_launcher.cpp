// Domain: local-control
#include "supervisor/task_launcher.hpp"
#include "common/env.hpp"
#include <windows.h>
#include <shellapi.h>
#include <filesystem>
#include <memory>

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    try {
        int count=0;
        auto argv=CommandLineToArgvW(GetCommandLineW(),&count);
        if(!argv) return 2;
        std::unique_ptr<void,decltype(&LocalFree)> owner(argv,LocalFree);
        if(count<2 || count>4) return 2;
        // A copy is staged directly under the installation's data directory.
        std::wstring module(32768,L'\0');
        const DWORD length=GetModuleFileNameW(nullptr,module.data(),static_cast<DWORD>(module.size()));
        if(length==0 || length>=module.size()) return 2;
        module.resize(length);
        namespace fs=std::filesystem;
        const auto bin=fs::path(module).parent_path().parent_path()/L"bin"/L"excubitor-supervisor.exe";
        if(!fs::is_regular_file(bin) || !fs::path(argv[1]).is_absolute() ||
           !fs::equivalent(bin,fs::path(argv[1]))) return 2;
        std::vector<std::string> args;
        for(int i=2;i<count;++i) args.push_back(excubitor::env::narrow(argv[i]));
        if(!excubitor::supervisor::valid_task_arguments(args)) return 2;
        auto line=L"\""+bin.wstring()+L"\"";
        for(int i=2;i<count;++i) {line+=L' ';line+=argv[i];}
        STARTUPINFOW startup{};
        startup.cb=sizeof(startup);
        PROCESS_INFORMATION child{};
        if(!CreateProcessW(bin.c_str(),line.data(),nullptr,nullptr,FALSE,
                           CREATE_NO_WINDOW|CREATE_UNICODE_ENVIRONMENT,nullptr,nullptr,&startup,&child))
            return static_cast<int>(GetLastError());
        CloseHandle(child.hThread);
        DWORD status=1;
        if(WaitForSingleObject(child.hProcess,INFINITE)==WAIT_OBJECT_0 &&
           !GetExitCodeProcess(child.hProcess,&status)) status=1;
        CloseHandle(child.hProcess);
        return static_cast<int>(status);
    } catch(...) {return 2;}
}
