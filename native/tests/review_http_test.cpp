// Domain: edge-access
#include "backend/offline_reads.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::offline;

LAPILLI_TEST("Review files bind repo, date, file and local origin before loading") {
    Reads reads;
    auto g = reads.acquire(Owner::isolated).value();
    Local who{true,false,"127.0.0.1","localhost:12345","http://localhost:12345","same-origin",{},12345};
    const auto path = "/api/v1/reviews/demo/2026-01-01/REVIEW.md";
    int loads = 0;
    auto load = [&] {
        ++loads;
        return Json{{"review_file",{{"repo","demo"},{"date","2026-01-01"},{"file","REVIEW.md"},{"state","present"},{"text",""}}}};
    };
    auto result = reads.local(g,who,"GET",path,{},load);
    LAPILLI_CHECK(result.status == 200 && result.markdown && result.markdown->empty());
    LAPILLI_CHECK_EQ(reads.local(g,who,"GET","/api/v1/reviews/other/2026-01-01/REVIEW.md",{},load).status,404);
    LAPILLI_CHECK_EQ(reads.local(g,who,"POST",path,{},load).status,405);
    who.header_names = {"X-Forwarded-For"};
    LAPILLI_CHECK_EQ(reads.local(g,who,"GET",path,{},load).status,403);
    LAPILLI_CHECK_EQ(loads,2);
}
