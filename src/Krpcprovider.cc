#include "Krpcprovider.h"
#include "KrpcProtocol.h"
#include "Krpccontroller.h"

#include <arpa/inet.h>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>
#include <stdexcept>
#include <utility>

namespace {
class KrpcClosure final : public google::protobuf::Closure
{
public:
    void Run() override { ++calls; }
    std::size_t calls = 0;
};
}  // namespace

void KrpcProvider::NotifyService(google::protobuf::Service* service)
{
    // Do not construct a second owner if the caller repeats the same pointer.
    for (const auto& entry : service_map)
        if (entry.second.service.get() == service)
            throw std::invalid_argument("service instance already registered");

    ServiceInfo service_info;
    service_info.service.reset(service);
    const auto* descriptor = service ? service->GetDescriptor() : nullptr;
    if (!descriptor)
        throw std::invalid_argument("missing service descriptor");

    for (int i = 0; i < descriptor->method_count(); ++i)
    {
        const auto* method = descriptor->method(i);
        service_info.method_map.emplace(method->name(), method);
    }
    const auto& name = descriptor->name();
    if (!service_map.try_emplace(name, std::move(service_info)).second)
        throw std::invalid_argument("duplicate service: " + name);
}

std::optional<KrpcProvider::Target> KrpcProvider::FindMethod(const std::string& service,
                                                             const std::string& method) const
{
    const auto it = service_map.find(service);
    if (it == service_map.end())
        return std::nullopt;
    const auto mit = it->second.method_map.find(method);
    if (mit == it->second.method_map.end())
        return std::nullopt;
    return Target{it->second.service.get(), mit->second};
}

bool KrpcProvider::Invoke(Target target, std::string_view payload, std::string& output)
{
    auto [service, method] = target;
    std::unique_ptr<google::protobuf::Message> request(service->GetRequestPrototype(method).New());
    if (!request->ParseFromArray(payload.data(), static_cast<int>(payload.size())))
        return false;
    std::unique_ptr<google::protobuf::Message> response(service->GetResponsePrototype(method).New());
    Krpccontroller controller;
    KrpcClosure done;
    // Service code must finish synchronously and may not retain these pointers.
    try
    {
        service->CallMethod(method, &controller, request.get(), response.get(), &done);
    }
    catch (...)
    {
        controller.Finish();
        return false;
    }
    controller.Finish();
    if (done.calls != 1 || controller.Failed())
        return false;
    return krpc_protocol::encode_response(*response, output);
}

bool KrpcProvider::ServeOne(int fd, krpc_transport::Deadline deadline) const
{
    std::uint32_t network_length = 0;
    if (krpc_transport::recv_exact(fd, reinterpret_cast<char*>(&network_length),
                                   sizeof(network_length), deadline) != sizeof(network_length))
        return false;
    const auto length = ntohl(network_length);
    if (length <= krpc_protocol::length_size || length > krpc_protocol::max_frame_size)
        return false;

    std::string input(reinterpret_cast<const char*>(&network_length), sizeof(network_length));
    input.resize(sizeof(network_length) + length);
    if (krpc_transport::recv_exact(fd, input.data() + sizeof(network_length), length, deadline) != length)
        return false;

    krpc_protocol::RequestFrame frame;
    if (krpc_protocol::decode_request(input, frame) != krpc_protocol::FrameStatus::complete)
        return false;
    const auto target = FindMethod(frame.header.service_name(), frame.header.method_name());
    if (!target)
        return false;

    std::string output;
    try
    {
        if (!Invoke(*target, frame.payload, output))
            return false;
    }
    catch (...)
    {
        return false;
    }
    iovec segment{output.data(), output.size()};
    return krpc_transport::write_all(fd, {&segment, 1}, deadline);
}
