// Domain: shared-primitives
#pragma once
#include <lapilli/crypto.hpp>
#include <chrono>
#include <charconv>
#include <mutex>
#include <map>

namespace excubitor::health_proof {
inline long long seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
inline std::string challenge(const std::string& key) {
    auto id=std::to_string(seconds())+"."+lapilli::crypto::random_hex(16);
    return id+"."+lapilli::crypto::hmac_sha256_hex(key,"ex/health/request/"+id);
}
inline bool consume(const std::string& key,std::string_view proof) {
    const auto dot=proof.find('.');
    if (key.empty() || dot==proof.npos || dot>12 || proof.size()!=dot+98 || proof[dot+33]!='.') return false;
    long long issued=0;
    const auto parsed=std::from_chars(proof.data(),proof.data()+dot,issued);
    const auto current=seconds();
    if (parsed.ec!=std::errc() || parsed.ptr!=proof.data()+dot || issued>current || issued<current-5) return false;
    const auto id=std::string(proof.substr(0,dot+33));
    if (!lapilli::crypto::constant_time_equal(proof.substr(dot+34),
             lapilli::crypto::hmac_sha256_hex(key,"ex/health/request/"+id))) return false;
    static std::mutex guard;
    static std::map<std::string,long long> used;
    const std::lock_guard lock(guard);
    std::erase_if(used,[&](const auto& entry){return entry.second<current-5;});
    return used.size()<4096 && used.emplace(id,issued).second;
}
inline std::string response(const std::string& key,std::string_view proof,const std::string& body) {
    return lapilli::crypto::hmac_sha256_hex(key,"ex/health/reply/"+std::string(proof)+"/"+body);
}
}
