#include "Krpcapplication.h"
#include "Krpcchannel.h"
#include "Krpccontroller.h"
#include "Krpcprovider.h"
#include "ZkServiceDiscovery.h"
#include "channel_echo.pb.h"
#include "loopback.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

namespace {
using namespace std::chrono_literals;
using krpc_test_support::check;

const std::string service_path = "/EchoService";
std::atomic<bool> stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

void stop_signal(int)
{
    stop_requested.store(true, std::memory_order_relaxed);
}

std::string endpoint()
{
    return "127.0.0.1:" + KrpcApplication::GetConfig().Load("rpcserverport");
}

class RegistryEcho final : public krpc_test::EchoService
{
public:
    void Echo(google::protobuf::RpcController*, const krpc_test::EchoRequest*,
              krpc_test::EchoResponse* response, google::protobuf::Closure* done) override
    {
        response->set_text(KrpcApplication::GetConfig().Load("rpcserverport"));
        done->Run();
    }
};

void serve()
{
    std::signal(SIGTERM, stop_signal);
    std::signal(SIGINT, stop_signal);
    KrpcProvider provider;
    provider.NotifyService(new RegistryEcho);
    provider.WatchStop(stop_requested);
    provider.Run();
}

void probe()
{
    ZkServiceDiscovery discovery;
    discovery.Init();
    KrpcChannel channel;
    krpc_test::EchoService::Stub stub(&channel);
    std::cout << "probe ready" << std::endl;
    for (std::string input; std::getline(std::cin, input);)
    {
        if (input == "nodes")
        {
            const auto nodes = discovery.GetNodes("EchoService");
            if (!nodes)
            {
                std::cout << "unavailable" << std::endl;
                continue;
            }
            std::set<int> ports;
            for (const auto& node : *nodes)
                ports.insert(std::stoi(node.substr(node.find(':') + 1)));
            std::cout << "nodes";
            for (int port : ports)
                std::cout << " " << port;
            std::cout << std::endl;
        }
        else if (input == "rpc")
        {
            Krpccontroller controller;
            krpc_test::EchoRequest request;
            krpc_test::EchoResponse response;
            stub.Echo(&controller, &request, &response, nullptr);
            std::cout << (controller.Failed() ? "failed" : "rpc " + response.text()) << std::endl;
        }
        else
            return;
    }
}

void register_endpoint()
{
    ZkClient client;
    client.Start();
    const auto value = endpoint();
    client.Create(service_path.c_str(), nullptr, 0);
    client.Create((service_path + "/" + value).c_str(), value.data(), value.size(), ZOO_EPHEMERAL);
    std::cout << "registration pending" << std::endl;
    client.WaitForRegistrations();
    std::cout << "registered" << std::endl;
    std::string input;
    std::getline(std::cin, input);
}

void admin()
{
    auto& config = KrpcApplication::GetConfig();
    const auto hosts = config.Load("zookeeperip") + ":" + config.Load("zookeeperport");
    const auto closer = [](zhandle_t* handle) { zookeeper_close(handle); };
    std::unique_ptr<zhandle_t, decltype(closer)> handle(zookeeper_init(hosts.c_str(), nullptr, 6000, nullptr, nullptr, 0), closer);
    check(handle != nullptr, "admin init failed");
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (zoo_state(handle.get()) != ZOO_CONNECTED_STATE)
    {
        check(std::chrono::steady_clock::now() < deadline, "admin connect timeout");
        std::this_thread::sleep_for(10ms);
    }
    std::cout << "admin ready" << std::endl;
    for (std::string input; std::getline(std::cin, input);)
    {
        std::istringstream line(input);
        std::string verb;
        int port = 0;
        line >> verb >> port;
        const auto address = "127.0.0.1:" + std::to_string(port);
        const auto path = service_path + "/" + address;
        if (verb == "owner")
        {
            Stat stat{};
            const int result = zoo_exists(handle.get(), path.c_str(), 0, &stat);
            check(result == ZOK || result == ZNONODE, "owner lookup failed");
            std::cout << "owner " << (result == ZOK ? stat.ephemeralOwner : 0) << std::endl;
            continue;
        }
        int result = ZOK;
        if (verb == "deny")
        {
            // Keep ADMIN permission so the test can restore READ without a child event.
            ACL acl{ZOO_PERM_ALL & ~ZOO_PERM_READ, ZOO_ANYONE_ID_UNSAFE};
            ACL_vector entries{1, &acl};
            result = zoo_create(handle.get(), path.c_str(), address.data(), address.size(),
                                &entries, ZOO_EPHEMERAL, nullptr, 0);
        }
        else if (verb == "allow")
            result = zoo_set_acl(handle.get(), path.c_str(), -1, &ZOO_OPEN_ACL_UNSAFE);
        else if (verb == "oversized")
        {
            const auto too_long = address + std::string(200, 'x');
            result = zoo_create(handle.get(), path.c_str(), too_long.data(), too_long.size(),
                                &ZOO_OPEN_ACL_UNSAFE, ZOO_EPHEMERAL, nullptr, 0);
        }
        else if (verb == "repair")
            result = zoo_set(handle.get(), path.c_str(), address.data(), address.size(), -1);
        else if (verb == "remove")
            result = zoo_delete(handle.get(), path.c_str(), -1);
        else if (verb == "remove-parent")
            result = zoo_delete(handle.get(), service_path.c_str(), -1);
        else
            return;
        check(result == ZOK, "admin operation failed");
        std::cout << "ok" << std::endl;
    }
}
}  // namespace

int main(int argc, char** argv)
{
    try
    {
        check(argc == 4, "usage: krpc_zk_tests server|probe|admin|register -i config");
        const std::string mode = argv[1];
        zoo_set_debug_level(ZOO_LOG_LEVEL_ERROR);
        KrpcApplication::Init(argc - 1, argv + 1);
        if (mode == "server")
            serve();
        else if (mode == "probe")
            probe();
        else if (mode == "admin")
            admin();
        else if (mode == "register")
            register_endpoint();
        else
            throw std::invalid_argument("invalid mode");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
