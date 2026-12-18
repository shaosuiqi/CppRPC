#pragma once

#include "KrpcSocket.h"

#include <google/protobuf/service.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <atomic>
#include <muduo/base/ThreadPool.h>
#include <muduo/net/EventLoop.h>
#include <muduo/net/TcpConnection.h>
#include <muduo/net/TcpServer.h>

class KrpcProvider
{
public:
    // Transfer ownership at startup, before serving requests.
    void NotifyService(google::protobuf::Service* service);

    // Handle one frame on a borrowed connected socket. Close it on failure.
    bool ServeOne(int fd, krpc_transport::Deadline deadline) const;

    void Run() { RunWithWorkers(); }
    // Run short, synchronous handlers on the connection's I/O loop.
    void RunReactor();
    // Use an independent pool without requiring a registry. One run per provider.
    void RunWithWorkers();
    std::size_t OutstandingRequests() const;
    void Quit();
    void WatchStop(const std::atomic<bool>& stop);

private:
    struct ServiceInfo
    {
        std::unique_ptr<google::protobuf::Service> service;
        std::unordered_map<std::string, const google::protobuf::MethodDescriptor*> method_map;
    };
    std::unordered_map<std::string, ServiceInfo> service_map;

    struct Target
    {
        google::protobuf::Service* service;
        const google::protobuf::MethodDescriptor* method;
    };
    std::optional<Target> FindMethod(const std::string& service, const std::string& method) const;
    static bool Invoke(Target target, std::string_view payload, std::string& output);

    static int ConfigInt(const char* key, int fallback, int maximum);
    static muduo::net::InetAddress ListenAddress();
    std::unique_ptr<muduo::net::TcpServer> CreateServer(const muduo::net::InetAddress& address);

    void OnConnection(const muduo::net::TcpConnectionPtr& conn);
    void OnMessage(const muduo::net::TcpConnectionPtr& conn, muduo::net::Buffer* buffer, muduo::Timestamp receive_time);
    void SendRpcResponse(const muduo::net::TcpConnectionPtr& conn, const std::string& output);

    using Dispatch = void (KrpcProvider::*)(const muduo::net::TcpConnectionPtr&, Target, std::string_view);
    void DispatchDirect(const muduo::net::TcpConnectionPtr& conn, Target target, std::string_view payload);
    void StartWorkers();
    bool TryStartTask();
    void FinishTask();
    void DispatchWorker(const muduo::net::TcpConnectionPtr& conn, Target target, std::string_view payload);
    Dispatch dispatch_ = &KrpcProvider::DispatchDirect;

    // Destroy the workers before the services they use.
    muduo::net::EventLoop event_loop;
    mutable std::mutex m_work_mutex;
    bool m_stopping = false;
    std::size_t m_outstanding = 0;
    std::size_t m_queue_limit = 4096;
    muduo::ThreadPool m_thread_pool;
};
