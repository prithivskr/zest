#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace zest
{

struct TransparentStringHash
{
    using is_transparent = void;

    std::size_t operator()(std::string_view s) const noexcept
    {
        return std::hash<std::string_view> { }(s);
    }

    std::size_t operator()(const std::string& s) const noexcept
    {
        return (*this)(std::string_view { s });
    }

    std::size_t operator()(const char* s) const noexcept
    {
        return (*this)(std::string_view { s });
    }
};

struct TransparentStringEqual
{
    using is_transparent = void;

    bool operator()(std::string_view lhs, std::string_view rhs) const noexcept
    {
        return lhs == rhs;
    }
};

} // namespace zest
