#pragma once

// winbase.h defines the macro Yield, the name of a template parameter of kelcoro
#ifdef _WIN32
#pragma push_macro("Yield")
#undef Yield
#endif

#include <kelcoro/channel.hpp>

#ifdef _WIN32
#pragma pop_macro("Yield")
#endif

namespace nio::io
{

/*
A generator that may co_await between its co_yield

    io::channel<std::string> produce()
    {
        while (std::optional<int> i = co_await some_async_get())
            co_yield std::to_string(*i);
    }

    co_foreach(std::string s, produce())
        use(s);
*/
template <typename T>
using channel = dd::channel<T>;

}
