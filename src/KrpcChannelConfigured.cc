#include "Krpcapplication.h"
#include "Krpcchannel.h"
#include "ZkServiceDiscovery.h"

#include <arpa/inet.h>
#include <charconv>
#include <mutex>
#include <string>

namespace {
KrpcChannel::Endpoint parse_endpoint(const std::string& address, const std::string& port_text)
{
    in_addr ip{};
    if (::inet_pton(AF_INET, address.c_str(), &ip) != 1 || !ip.s_addr || ip.s_addr == INADDR_NONE)
        return {};
    std::uint16_t port = 0;
    const auto* end = port_text.data() + port_text.size();
    const auto parsed = std::from_chars(port_text.data(), end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !port)
        return {};
    return {ip.s_addr, port};
}

KrpcChannel::Endpoint configured_endpoint()
{
    auto& config = KrpcApplication::GetConfig();
    return parse_endpoint(config.Load("rpcserverip"), config.Load("rpcserverport"));
}

KrpcChannel::Endpoint registered_endpoint(const std::string& node)
{
    const auto colon = node.find(':');
    if (colon == std::string::npos || node.find('\0') != std::string::npos)
        return {};
    return parse_endpoint(node.substr(0, colon), node.substr(colon + 1));
}
}  // namespace

KrpcChannel::KrpcChannel(bool) : KrpcChannel(configured_endpoint())
{
    auto& config = KrpcApplication::GetConfig();
    if (config.Load("zookeeperip").empty() && config.Load("zookeeperport").empty())
        return;
    resolve_ = [](const std::string& service, std::uint64_t key) {
        static ZkServiceDiscovery discovery;
        static std::once_flag init;
        std::call_once(init, [] { discovery.Init(); });
        const auto nodes = discovery.GetNodes(service);
        std::vector<Endpoint> endpoints;
        if (nodes)
            for (const auto& node : *nodes)
                if (auto endpoint = registered_endpoint(node); endpoint.port)
                    endpoints.push_back(endpoint);
        return endpoints.empty() ? Endpoint{} : endpoints[key % endpoints.size()];
    };
}
