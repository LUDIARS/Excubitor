// Domain: compute
// The two kinds of make_provider (aws_compute/provider.hpp).
#pragma once

#include "aws_compute/provider.hpp"

namespace excubitor::aws_compute {

std::unique_ptr<ComputeProvider> make_ec2_provider(AwsProtocol protocol, const Json& target);
std::unique_ptr<ComputeProvider> make_fargate_provider(AwsProtocol protocol, const Json& target);

} // namespace excubitor::aws_compute
