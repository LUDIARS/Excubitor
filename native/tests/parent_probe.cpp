// Domain: test-environment
// Isolated native service. It binds loopback, reports the version supplied by Ex,
// and can be told to return bad health by a file in this release directory.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdlib>
#include <string>

#include "secrets/cipher.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <filesystem>

// Only run by parent_update.py inside an empty private fixture directory.
int prepare_vault() {
    namespace crypto=lapilli::crypto;
    if (!std::filesystem::is_empty(".")) return 3;
    const auto key=crypto::random_bytes(32), iv=crypto::random_bytes(12);
    std::string tag;
    const std::string name="CONCORDIA_SECRET_KEY";
    const auto ct=excubitor::secrets::aes_256_gcm_seal(key,iv,name,crypto::random_hex(32),tag);
    const lapilli::Json sealed={{"iv",crypto::base64_encode(iv)},{"ct",crypto::base64_encode(ct)},{"tag",crypto::base64_encode(tag)}};
    const lapilli::Json doc={{"version",1},{"bindings",{{"concordia",{name}}}},
                             {"entries",{{name,{{"sealed",sealed},{"updated_at",1}}}}}};
    lapilli::fs::write_file("vault.key",crypto::base64_encode(key),true);
    std::filesystem::permissions("vault.key",std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    lapilli::fs::write_file("vault.json",doc.dump(),true);
    return 0;
}

int main(int argc,char** argv) {
    if (argc==2 && std::string(argv[1])=="--prepare-test-vault") return prepare_vault();
    if (!std::getenv("CONCORDIA_SECRET_KEY") || std::string(std::getenv("CONCORDIA_SECRET_KEY")).size()!=64) return 4;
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
