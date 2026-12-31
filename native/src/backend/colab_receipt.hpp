// Domain: http-api
#pragma once
#include "backend/offline_reads.hpp"
#include <algorithm>
#include <set>

namespace excubitor::offline {
// An extra selection constraint for the isolated reader, never an authorization.
struct ColabSelection {
    std::string id, program, revision, gpu;
    std::set<std::string> outputs;
};

namespace colab_detail {
inline void require(bool condition) {
    if (!condition) throw std::invalid_argument("invalid receipt");
}
inline bool hex(const std::string& s,std::size_t n) {
    return s.size()==n && s.find_first_not_of("0123456789abcdef")==s.npos;
}
inline bool identifier(const std::string& s,std::size_t max) {
    return !s.empty() && s.size()<=max && s.find_first_of("._-")!=0 &&
        s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")==s.npos;
}
inline bool one(const Json& v,std::initializer_list<const char*> values) {
    return v.is_string() && std::any_of(values.begin(),values.end(),[&](const char* x){return v==x;});
}
inline bool phase(const Json& v) {
    return one(v,{"accepted","allocating","executing","collecting","releasing","release_unknown"});
}
inline bool number(const Json& v) {
    return v.is_number_integer() && v>=0 && v<=9007199254740991LL;
}

// See src/colab/journal.ts colabReceipt. Never pass nested objects through.
inline Json project(const Json& job,const ColabSelection& selected) {
    const auto& request=job.at("request");
    auto uuid=selected.id;
    require(uuid.size()==36 && uuid[8]=='-' && uuid[13]=='-' && uuid[18]=='-' && uuid[23]=='-' &&
            uuid[14]=='4' && std::string_view("89ab").find(uuid[19])!=std::string_view::npos);
    std::erase(uuid,'-');
    require(hex(uuid,32) && job.at("id")==selected.id && request.at("programId")==selected.program &&
            identifier(selected.program,80) && request.at("sourceRevision")==selected.revision &&
            hex(selected.revision,40) && request.at("gpu")==selected.gpu &&
            one(request.at("gpu"),{"T4","L4","G4","H100","A100"}) &&
            request.at("code")=="public" && request.at("data")=="non_confidential" &&
            request.at("ownerStart")==true);
    const auto& outcome=job.at("outcome");
    const auto& stop=job.at("stopReason");
    const auto& created=job.at("createdAt");
    const auto& deadline=job.at("deadlineAt");
    require(phase(job.at("phase")) && number(created) && number(deadline) && deadline>created);
    require(stop.is_null() || one(stop,{"cancelled","deadline","interrupted"}));
    require(outcome.is_null() || one(outcome,{"completed","failed","unknown","cancelled","deadline","interrupted"}));
    const auto& history=job.at("events");
    require(history.is_array() && !history.empty() && history.size()<=64 &&
            history.front().at("phase")=="accepted" && history.front().at("at")==created &&
            history.back().at("phase")==job.at("phase"));
    Json events=Json::array();
    for (const auto& e:history) {
        require(number(e.at("at")) && phase(e.at("phase")));
        events.push_back(Json{{"at",e.at("at")},{"phase",e.at("phase")}});
    }
    const auto& stored=job.at("files");
    require(stored.is_array() && stored.size()<=9);
    Json files=Json::array();
    std::set<std::string> seen;
    for (const auto& file:stored) {
        const auto name=file.at("name").get<std::string>();
        require(selected.outputs.contains(name) && identifier(name,120) && name.back()!='.' &&
                seen.insert(name).second && number(file.at("bytes")) && file.at("bytes")<=16777216 &&
                hex(file.at("sha256").get<std::string>(),64));
        files.push_back(Json{{"name",name},{"bytes",file.at("bytes")},{"sha256",file.at("sha256")}});
    }
    return Json{{"id",selected.id},{"programId",selected.program},{"sourceRevision",selected.revision},
                {"gpu",selected.gpu},{"phase",job.at("phase")},{"outcome",outcome},{"stopReason",stop},
                {"createdAt",created},{"deadlineAt",deadline},{"files",files},{"events",events}};
}
} // namespace colab_detail
} // namespace excubitor::offline
