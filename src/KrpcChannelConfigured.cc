#include "Krpcapplication.h"
#include "Krpcchannel.h"

#include <arpa/inet.h>
#include <charconv>
#include <string>

namespace {
KrpcChannel::Endpoint configured_endpoint()
{
    auto& config = KrpcApplication::GetConfig();
    const std::string address = config.Load("rpcserverip");
    const std::string port_text = config.Load("rpcserverport");
    in_addr ip{};
    if (::inet_pton(AF_INET, address.c_str(), &ip) != 1)
        return {};

    std::uint16_t port = 0;
    const char* const end = port_text.data() + port_text.size();
    const auto port_result = std::from_chars(port_text.data(), end, port);
    if (port_result.ec != std::errc{} || port_result.ptr != end || port == 0)
        return {};

    return {ip.s_addr, port};
}
}  // namespace

KrpcChannel::KrpcChannel(bool) : KrpcChannel(configured_endpoint())
{
}
