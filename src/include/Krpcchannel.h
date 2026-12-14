#pragma once

#include "KrpcSocket.h"

#include <google/protobuf/service.h>

#include <cstdint>
#include <functional>
#include <string>

class KrpcChannel : public google::protobuf::RpcChannel
{
public:
    struct Endpoint
    {
        std::uint32_t ip = 0;  // Network byte order.
        std::uint16_t port = 0;  // Host byte order.
    };

    KrpcChannel(bool connectNow = false);
    explicit KrpcChannel(Endpoint endpoint);
    ~KrpcChannel() override = default;

    void CallMethod(const google::protobuf::MethodDescriptor* method,
                    google::protobuf::RpcController* controller,
                    const google::protobuf::Message* request,
                    google::protobuf::Message* response,
                    google::protobuf::Closure* done) override;

private:
    using Exchange = std::function<bool(int)>;
    using Resolve = std::function<Endpoint(const std::string&, std::uint64_t)>;
    // Return whether a socket was acquired. The exchange result determines reuse.
    using UseConnection = std::function<bool(Endpoint, krpc_transport::Deadline, const Exchange&)>;

    const char* Invoke(const google::protobuf::MethodDescriptor& method,
                       const google::protobuf::Message& request,
                       google::protobuf::Message& response);

    Resolve resolve_;
    UseConnection use_connection_;
};
