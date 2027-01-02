// Domain: http-api
#include "backend/offline_reads.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::offline;

LAPILLI_TEST("Exclusive reads reject stale generations and release by the previous owner") {
    Reads reads;
    auto first = reads.acquire(Owner::isolated).value();
    LAPILLI_CHECK(!reads.acquire(Owner::node));
    LAPILLI_CHECK(reads.release(first));
    auto second = reads.acquire(Owner::isolated).value();
    LAPILLI_CHECK(!reads.release(first));
    LAPILLI_CHECK_EQ(reads.local(first,{},"GET","/api/v1/reviews",{}).status,503);
    LAPILLI_CHECK_EQ(reads.remote(first,{},"POST","/mcp","",{}).status,503);
    LAPILLI_CHECK_EQ(reads.local(second,{},"GET","/api/v1/reviews",{}).status,403);
    LAPILLI_CHECK(reads.release(second));
}
