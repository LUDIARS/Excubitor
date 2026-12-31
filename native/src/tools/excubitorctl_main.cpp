// Domain: local-control
#ifdef __linux__
#include "local_control/settings.hpp"
#include "local_control/private_override.hpp"
#include <unistd.h>
#include <iostream>
#endif
// excubitorctl: the C++ build of the local-control CLI (see local_control/ctl.hpp).
#include "local_control/ctl.hpp"
#include "preflight/cli.hpp"

#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include "common/env.hpp"

#include <fcntl.h>
#include <io.h>
#endif

#ifdef EXCUBITOR_PARENT_UPDATE
namespace excubitor::update { int parent_update(const std::string&); }
#endif

namespace {

void write_all(std::FILE* stream, const std::string& text) {
    if (text.empty()) return;
    std::fwrite(text.data(), 1, text.size(), stream);
    std::fflush(stream);
}

int run(const std::vector<std::string>& args) {
#ifdef __linux__
    if (args.size()>=2 && args[0]=="settings" && args[1]=="replace-private")
        return excubitor::local_control::replace_private(args);
    if (args==std::vector<std::string>{"settings","set-public","--stdin"}) {
        try {
            std::string line;
            if (!isatty(STDIN_FILENO) && std::getline(std::cin,line) && line.size()<=32768) {
                auto input=lapilli::json::parse(line);
                if (input.is_object() && !input.contains("op")) {
                    input["op"]="set-public";
                    auto result=excubitor::local_control::service_settings(input);
                    std::cout<<result.dump()<<std::endl;
                    return result.at("status")==200?0:1;
                }
            }
        } catch (...) {}
        std::cerr<<"invalid settings input"<<std::endl;
        return 2;
    }
#endif
#ifdef EXCUBITOR_PARENT_UPDATE
    if (args.size()==2 && args[0]=="parent-update") return excubitor::update::parent_update(args[1]);
#endif
#ifdef _WIN32
    // Node writes "\n" and UTF-8 bytes as they are: no CRLF translation.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    const auto result =
        !args.empty() && args[0]=="preflight"
            ? excubitor::preflight::run_cli({args.begin()+1,args.end()})
            : excubitor::local_control::run_excubitorctl(args, excubitor::local_control::default_ctl_dependencies());
    write_all(stdout, result.out);
    write_all(stderr, result.err);
    return result.exit_code;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(excubitor::env::narrow(argv[i]));
    return run(args);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
