// Domain: local-control
#pragma once
#include <memory>
#include <string>
namespace excubitor::backend {
class OwnerReceiver {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit OwnerReceiver(const std::string& directory);
    ~OwnerReceiver();
};
}
