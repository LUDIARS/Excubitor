// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
#include "common/shared_library.hpp"

#include <lapilli/fs.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace excubitor {

SharedLibrary::SharedLibrary(const std::string& path) {
#ifdef _WIN32
    // LoadLibrary wants back slashes.
    handle_ = LoadLibraryExW(lapilli::fs::from_utf8(path).make_preferred().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
#else
    handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

SharedLibrary::~SharedLibrary() {
    if (handle_ == nullptr) return;
#ifdef _WIN32
    FreeLibrary(static_cast<HMODULE>(handle_));
#else
    dlclose(handle_);
#endif
}

void* SharedLibrary::symbol(const char* name) const {
#ifdef _WIN32
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
    void* const found = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    void* const found = dlsym(handle_, name);
#endif
    if (found == nullptr) throw std::runtime_error(std::string("the library has no ") + name);
    return found;
}

} // namespace excubitor
