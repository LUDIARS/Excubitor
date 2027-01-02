// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// A library that is loaded while running and never linked: DuckDB's and PostgreSQL's come with their own installations.
#pragma once

#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace excubitor {

class SharedLibrary {
public:
    /** Looks beside the library itself for those it needs. loaded() tells whether it worked. */
    explicit SharedLibrary(const std::string& path);
    ~SharedLibrary();
    SharedLibrary(const SharedLibrary&) = delete;
    SharedLibrary& operator=(const SharedLibrary&) = delete;

    [[nodiscard]] bool loaded() const { return handle_ != nullptr; }
    /** Points `target` at the function `name`. Throws std::runtime_error when there is none. */
    template <typename Function>
        requires std::is_pointer_v<Function> && std::is_function_v<std::remove_pointer_t<Function>>
    void bind(const char* name, Function& target) const {
        void* const found = symbol(name);
        static_assert(sizeof found == sizeof target);
        std::memcpy(&target, &found, sizeof target);
    }

private:
    [[nodiscard]] void* symbol(const char* name) const;
    void* handle_ = nullptr;
};

} // namespace excubitor
