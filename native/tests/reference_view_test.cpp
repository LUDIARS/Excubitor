// Domain: secrets
#include "secrets/reference_view.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::secrets;

LAPILLI_TEST("A masked reference is bound to the caller and current generation") {
    ReferenceView view;
    VerifiedCaller caller{true,"demo"};
    view.replace("demo",lapilli::Json{{"KEY","private"}});
    auto grant = view.authorize(caller,"demo",{"KEY"}).reference.value();
    LAPILLI_CHECK(view.masked(caller,grant).value().dump().find("private") == std::string::npos);
    LAPILLI_CHECK(!view.masked({true,"other"},grant));
    LAPILLI_CHECK_EQ(view.authorize(caller,"demo",{"OTHER"}).status,403);
    view.replace("demo",lapilli::Json{{"KEY","new"}});
    LAPILLI_CHECK(!view.masked(caller,grant));
    view.revoke("demo");
    LAPILLI_CHECK(!view.authorize(caller,"demo").reference);
}
