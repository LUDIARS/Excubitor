// Domain: federation
#include "federation/mesh_coverage.hpp"
#include <lapilli/test/check.hpp>
#include <fstream>
using namespace excubitor::federation;

namespace {
lapilli::Json fixture(const char* file) {
    std::ifstream in(file);
    std::string line;
    lapilli::Json rows = lapilli::Json::array();
    while (std::getline(in,line)) rows.push_back(lapilli::json::parse(line));
    LAPILLI_CHECK(!rows.empty());
    return rows;
}
}

LAPILLI_TEST("Mesh projections preserve stale provenance and ignore untrusted link attribution") {
    auto self = lapilli::json::parse(R"({"node":"a","services":[],"links":[]})");
    auto other = lapilli::json::parse(R"({"node":"b","services":[{"code":"demo","name":"Demo","project_code":"ex","repository":"stale","kind":"managed","covered":true,"source":"catalog","health":{"state":"down","checked_at":1}}],"links":[{"node":"a","status":"up","latency_ms":2,"checked_at":1,"last_ok_at":1,"error":null,"from":"forged"}]})");
    CoveragePeer peers[]{{&other,10}};
    LAPILLI_CHECK(mesh_node_counts(self,peers,111,100) == fixture(EXCUBITOR_MESH_COUNTS));
    LAPILLI_CHECK(mesh_links(self,peers,111,100).value() == fixture(EXCUBITOR_MESH_LINKS));
    LAPILLI_CHECK(mesh_coverage(self,peers,111,100).value() == fixture(EXCUBITOR_MESH_GOLDEN));
    LAPILLI_CHECK(mesh_coverage(self,peers,110,100).value().at(0).at("repository") == "stale");
}
