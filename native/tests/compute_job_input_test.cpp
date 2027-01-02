// Domain: compute
#include "backend/compute_job_input.hpp"
#include <lapilli/test/check.hpp>
using excubitor::backend::parse_compute_job_input;

LAPILLI_TEST("Compute job validates date, closed schema and bounded inputs") {
    lapilli::Json job{{"job_id","job:1"},{"target_id","t1"},{"runner","worker"},{"deadline","2028-02-29T09:00:00+09:00"}};
    LAPILLI_CHECK(parse_compute_job_input(job).value().at("inputs").is_object());
    auto bad = job;
    bad["deadline"] = "2027-02-29T09:00:00Z";
    LAPILLI_CHECK(!parse_compute_job_input(bad));
    job["inputs"] = {{"KEY",std::string(512,'x')}};
    LAPILLI_CHECK(parse_compute_job_input(job).has_value());
    job["inputs"]["KEY"] = std::string(513,'x');
    LAPILLI_CHECK(!parse_compute_job_input(job));
    job.erase("inputs");
    job["authorized"] = true;
    LAPILLI_CHECK(!parse_compute_job_input(job));
}
