#include "Krpcprovider.h"
#include "zookeeperutil.h"
#include "Krpcapplication.h"

#include <iostream>

void KrpcProvider::Run()
{
    auto& config = KrpcApplication::GetConfig();
    if (config.Load("zookeeperip").empty() && config.Load("zookeeperport").empty())
    {
        RunWithWorkers();
        return;
    }
    const auto address = ListenAddress();
    const auto ip = address.toIp();
    const auto port = address.toPort();
    auto server = CreateServer(address);
    ZkClient zkclient;
    zkclient.Start();
    StartWorkers();
    server->start();

    for (auto &sp : service_map)
    {
        std::string service_path = "/" + sp.first;
        zkclient.Create(service_path.c_str(), nullptr, 0);

        std::string ip_port = ip + ":" + std::to_string(port);
        std::string instance_path = service_path + "/" + ip_port;
        zkclient.Create(instance_path.c_str(), ip_port.c_str(), ip_port.length(), ZOO_EPHEMERAL);
    }

    zkclient.WaitForRegistrations();
    std::cout << "RpcProvider start service at ip:" << ip << " port:" << port << std::endl;

    event_loop.loop();
    m_thread_pool.stop();
}
