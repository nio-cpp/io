#include "nio/io/resolve.hpp"

#include <algorithm>
#include <memory>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>

#include <netdb.h>
#endif

namespace nio::io::blocking
{

namespace
{
    // a name without addresses is no error
    std::expected<std::vector<core::ipv4>, io::errc> from_gai_error(int rc)
    {
        // not a switch: some of them are one value on some systems
        if (rc == EAI_NONAME) {
            return {};
        }
#ifdef EAI_NODATA
        if (rc == EAI_NODATA) {
            return {};
        }
#endif
#ifdef EAI_ADDRFAMILY
        if (rc == EAI_ADDRFAMILY) {
            return {};
        }
#endif
        // the DNS server has not answered
        if (rc == EAI_AGAIN) {
            return std::unexpected(io::errc::network_unreachable);
        }
        if (rc == EAI_MEMORY) {
            return std::unexpected(io::errc::no_resources);
        }
        return std::unexpected(io::errc::unknown);
    }
}

std::expected<std::vector<core::ipv4>, io::errc> resolve_ipv4(core::zstring_view host)
{
    addrinfo hints {};
    hints.ai_family = AF_INET;
    // one entry for each address
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    if (const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &list); rc != 0) {
        return from_gai_error(rc);
    }
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owner(list, &freeaddrinfo);
    std::vector<core::ipv4> ips;
    for (const addrinfo* a = list; a; a = a->ai_next) {
        const core::ipv4 ip = core::ipv4::from_big_endian(reinterpret_cast<const sockaddr_in*>(a->ai_addr)->sin_addr.s_addr);
        if (std::ranges::find(ips, ip) == ips.end()) {
            ips.push_back(ip);
        }
    }
    return ips;
}

}
