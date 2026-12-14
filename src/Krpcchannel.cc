#include "Krpcchannel.h"
#include "KrpcProtocol.h"

#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>

#include <atomic>
#include <cerrno>
#include <exception>
#include <span>
#include <unistd.h>
#include <vector>

namespace {
std::atomic<std::uint64_t> next_route_key{0};

thread_local std::string t_args;
thread_local std::string t_header;
thread_local std::vector<char> t_recv;

struct Socket
{
    const int fd;
    ~Socket() { ::close(fd); }
};

struct SocketExchange
{
    std::span<iovec> segments;
    google::protobuf::Message& response;
    krpc_transport::Deadline deadline;
    const char* error = nullptr;

    bool operator()(int fd)
    {
        error = Transfer(fd);
        return error == nullptr;
    }

    const char* Transfer(int fd);
};

const char* SocketExchange::Transfer(int fd)
{
    if (!krpc_transport::write_all(fd, segments, deadline))
        return errno == ETIMEDOUT ? "Timed out sending request. Remote result unknown."
                                  : "Send failed. Remote result unknown.";

    std::uint32_t network_length = 0;
    auto count = krpc_transport::recv_exact(fd, reinterpret_cast<char*>(&network_length),
                                            sizeof(network_length), deadline);
    if (count != sizeof(network_length))
        return count < 0 && errno == ETIMEDOUT ? "Timed out reading response header. Remote result unknown."
                                               : "Response header incomplete. Remote result unknown.";

    const auto length = krpc_protocol::decode_response_size(network_length);
    if (!length)
        return "Response exceeds frame limit. Remote result unknown.";

    t_recv.resize(*length);
    count = krpc_transport::recv_exact(fd, t_recv.data(), *length, deadline);
    if (count != static_cast<ssize_t>(*length))
        return count < 0 && errno == ETIMEDOUT ? "Timed out reading response body. Remote result unknown."
                                               : "Response body incomplete. Remote result unknown.";

    if (!response.ParseFromArray(t_recv.data(), static_cast<int>(*length)))
    {
        response.Clear();
        return "Response is not a valid Protobuf message. Remote result unknown.";
    }
    return nullptr;
}
}  // namespace

KrpcChannel::KrpcChannel(Endpoint endpoint)
    : resolve_([endpoint](const std::string&, std::uint64_t) { return endpoint; }),
      use_connection_([](Endpoint target, krpc_transport::Deadline deadline, const Exchange& exchange) {
          const int fd = krpc_transport::connect_to(target.ip, target.port, deadline);
          if (fd < 0)
              return false;
          const Socket socket{fd};
          exchange(socket.fd);
          return true;
      })
{
}

const char* KrpcChannel::Invoke(const google::protobuf::MethodDescriptor& method,
                                const google::protobuf::Message& request,
                                google::protobuf::Message& response)
{
    const auto& service_name = method.service()->name();
    const auto endpoint = resolve_(service_name, next_route_key.fetch_add(1, std::memory_order_relaxed));
    if (!endpoint.ip || !endpoint.port)
        return "No endpoint for this RPC service.";

    if (request.ByteSizeLong() > krpc_protocol::max_frame_size || !request.SerializeToString(&t_args))
        return "Cannot serialize request or request exceeds frame limit.";

    krpc_protocol::RequestPrefix prefix{};
    if (!krpc_protocol::encode_request_header(service_name, method.name(), t_args.size(), prefix, t_header))
        return "Invalid request header or frame exceeds limit.";

    iovec segments[] = {{&prefix.total_network, sizeof(prefix.total_network)},
                        {&prefix.header_network, sizeof(prefix.header_network)},
                        {t_header.data(), t_header.size()}, {t_args.data(), t_args.size()}};

    const auto deadline = krpc_transport::Clock::now() + std::chrono::milliseconds(2500);
    SocketExchange exchange{segments, response, deadline};
    if (!use_connection_(endpoint, deadline, std::ref(exchange)))
        return "Connection unavailable before sending.";
    return exchange.error;
}

void KrpcChannel::CallMethod(const google::protobuf::MethodDescriptor* method,
                             google::protobuf::RpcController* controller,
                             const google::protobuf::Message* request,
                             google::protobuf::Message* response,
                             google::protobuf::Closure* done)
{
    const char* error = nullptr;
    try
    {
        error = method && request && response ? Invoke(*method, *request, *response)
                                              : "Missing RPC method or message.";
    }
    catch (const std::exception& exception)
    {
        if (controller)
            controller->SetFailed(exception.what());
    }

    if (error && controller)
        controller->SetFailed(error);
    if (done)
        done->Run();
}
