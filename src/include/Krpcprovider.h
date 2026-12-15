#pragma once

#include "KrpcSocket.h"

#include <google/protobuf/service.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

class KrpcProvider
{
public:
    // Transfer ownership at startup, before serving requests.
    void NotifyService(google::protobuf::Service* service);

    // Handle one frame on a borrowed connected socket. Close it on failure.
    bool ServeOne(int fd, krpc_transport::Deadline deadline) const;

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
};
