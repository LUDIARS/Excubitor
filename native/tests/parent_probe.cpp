// Isolated native service. It binds loopback, reports the version supplied by Ex,
// and can be told to return bad health by a file in this release directory.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdlib>
#include <string>

int main() {
    const int s=socket(AF_INET,SOCK_STREAM,0);
    int one=1;
    setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    addr.sin_port=htons(std::atoi(std::getenv("CONCORDIA_PORT")));
    if(bind(s,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) || listen(s,8)) return 1;
    for (;;) {
        auto c=accept(s,nullptr,nullptr);
        if(c<0) return 2;
        char buf[4096];
        if(read(c,buf,sizeof(buf))>0) {
            const std::string version=access("web/bad",F_OK)==0?"invalid":std::getenv("EXCUBITOR_SERVICE_VERSION");
            const std::string body=R"({"service":"concordia","runtime":"native","mode":"org","ok":true,"version":")"+version+R"("})";
            const auto resp="HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: "+
                std::to_string(body.size())+"\r\n\r\n"+body;
            send(c,resp.data(),resp.size(),MSG_NOSIGNAL);
        }
        close(c);
    }
}
