#pragma once

#include <format>

namespace nio
{
template <typename T, typename CharT>
concept formattable = requires(T&& t, std::basic_format_context<typename std::basic_string<CharT>::iterator, CharT>& ctx) {
    { std::formatter<std::remove_reference_t<T>, CharT> {}.format(std::forward<T>(t), ctx) } -> std::same_as<typename std::basic_format_context<typename std::basic_string<CharT>::iterator, CharT>::iterator>;
};
}

//-V::1061
namespace std
{

template <typename T>
    requires nio::formattable<T, char>
void PrintTo(const T& t, std::ostream* os)
{
    std::format_to(std::ostreambuf_iterator(*os), "{}", t);
}
} // namespace std
