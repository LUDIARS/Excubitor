// Domain: test-environment
#include "backend/observation_owner.hpp"

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        excubitor::backend::BackendLease lease(argv[1]);
        return 0;
    } catch (const std::exception&) {
        return 1;
    }
}
