// Domain: secrets
#include "vault/status_metadata.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::vault;

LAPILLI_TEST("Metadata cannot silently merge duplicate entries or unresolved bindings") {
    StatusMetadata source;
    source.entries.push_back({"KEY",100});
    LAPILLI_CHECK(project_metadata(source).has_value());
    source.entries.push_back({"KEY",200});
    LAPILLI_CHECK(!project_metadata(source));
    LAPILLI_CHECK(audit_binding({{"KEY"},{"KEY"}},{}) == BindingState::present);
    LAPILLI_CHECK(audit_binding({{},{"KEY"}},{}) == BindingState::missing);
    LAPILLI_CHECK(audit_binding({},{{"project",{}}}) == BindingState::indeterminate);
}
