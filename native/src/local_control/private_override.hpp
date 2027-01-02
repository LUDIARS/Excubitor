// Domain: local-control
#pragma once
#ifdef __linux__
#include "local_control/connection.hpp"
#include "local_control/settings.hpp"
#include <lapilli/crypto.hpp>
#include <charconv>
#include <cstdio>
#include <poll.h>
#include <sys/resource.h>
#include <termios.h>
#include <unistd.h>

namespace excubitor::local_control {
namespace private_input {
inline void check(bool ok) {
    if (!ok) throw std::runtime_error("private input unavailable");
}
struct Buffer {
    std::string bytes;
    ~Buffer() { lapilli::crypto::cleanse(bytes); }
};
class Terminal {
    termios original{};
public:
    Terminal() {
        const rlimit off{0,0};
        check(!setrlimit(RLIMIT_CORE,&off) && isatty(STDIN_FILENO) && isatty(STDERR_FILENO) &&
              tcgetpgrp(STDIN_FILENO)==getpgrp() && tcgetpgrp(STDERR_FILENO)==getpgrp() &&
              !tcgetattr(STDIN_FILENO,&original));
        auto hidden=original;
        hidden.c_lflag &= ~static_cast<tcflag_t>(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
        hidden.c_iflag &= ~static_cast<tcflag_t>(IXON|ISTRIP|INLCR|IGNCR);
        hidden.c_cc[VMIN]=1;
        hidden.c_cc[VTIME]=0;
        check(!tcsetattr(STDIN_FILENO,TCSAFLUSH,&hidden));
    }
    ~Terminal() { tcsetattr(STDIN_FILENO,TCSAFLUSH,&original); }
    void input(const char* prompt,Buffer& out) {
        out.bytes.reserve(4096);
        std::fputs(prompt,stderr);
        std::fflush(stderr);
        for (;;) {
            pollfd wait{STDIN_FILENO,POLLIN,0};
            char ch{};
            check(poll(&wait,1,60000)==1 && read(STDIN_FILENO,&ch,1)==1);
            if (ch=='\n' || ch=='\r') break;
            check(static_cast<unsigned char>(ch)>=32 && ch!=127 && out.bytes.size()<4096);
            out.bytes.push_back(ch);
        }
        check(!out.bytes.empty());
    }
};
}

// No stdin pipe, argv value, JSON dump, automatic start or retry. Keep
// credentials and plaintext out of both the operation queue and the response.
inline int replace_private(const std::vector<std::string>& args) {
    using namespace private_input;
    try {
        check(args.size()==5);
        long long revision=0;
        const auto& number=args.at(4);
        const auto parsed=std::from_chars(number.data(),number.data()+number.size(),revision);
        check(parsed.ec==std::errc{} && revision>0 && std::to_string(revision)==number);
        Buffer proof,value,wire;
        {
            Terminal tty;
            tty.input("Owner proof (hidden) > ",proof);
            tty.input("\nNew value (hidden) > ",value);
        }
        const auto timeout=std::chrono::seconds(10);
        auto channel=connect_endpoint(endpoint(env::process_reader(),env::current_uid()),timeout);
        check(channel->installed_supervisor());
        const auto id=random_uuid();
        Json body={{"op","replace-private"},{"name",args[3]},{"revision",revision}};
        body["token"]=std::move(proof.bytes);
        body["value"]=std::move(value.bytes);
        Json request={{"protocol_version",1},{"operation_id",id},{"action","service-settings"},
                      {"actor","settings"},{"target",{{"kind","service"},{"code",args[2]}}}};
        request["parameters"]=std::move(body);
        wire.bytes=request.dump();
        for (const auto name:{"value","token"})
            lapilli::crypto::cleanse(request["parameters"][name].get_ref<std::string&>());
        channel->write_all(wire.bytes,timeout);
        channel->write_all("\n",timeout);
        NewlineJsonFramer framer(2048);
        for (;;) {
            auto chunk=channel->read_some(timeout);
            check(chunk.has_value());
            for (const auto& line:framer.push(*chunk)) {
                auto response=lapilli::json::parse(line);
                check(response.at("operation_id")==id && response.at("state")=="completed" &&
                      response.at("payload").at("status")==200 && response.at("payload").at("saved")==true);
                std::fputs("\nSaved. No service restarted.\n",stderr);
                return 0;
            }
        }
    } catch (...) {
        std::fputs("\nSave not confirmed. Check the audit and revision before retrying.\n",stderr);
        return 1;
    }
}
}
#endif
