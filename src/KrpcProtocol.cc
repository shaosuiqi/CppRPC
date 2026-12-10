#include "KrpcProtocol.h"

#include <arpa/inet.h>
#include <cstring>
#include <utility>

namespace krpc_protocol {
namespace {

std::uint32_t read_network_length(std::string_view input)
{
    std::uint32_t network_length;
    std::memcpy(&network_length, input.data(), length_size);
    return ntohl(network_length);
}

}  // namespace

bool encode_request_header(std::string_view service, std::string_view method, std::size_t payload_size,
                           RequestPrefix& prefix, std::string& header_bytes)
{
    if (service.empty() || method.empty() || service.size() > max_frame_size ||
        method.size() > max_frame_size || payload_size > max_frame_size)
        return false;

    Krpc::RpcHeader header;
    header.set_service_name(service.data(), service.size());
    header.set_method_name(method.data(), method.size());
    header.set_args_size(static_cast<std::uint32_t>(payload_size));
    const auto header_size = header.ByteSizeLong();
    if (header_size > max_frame_size - length_size ||
        payload_size > max_frame_size - length_size - header_size ||
        !header.SerializeToString(&header_bytes))
        return false;

    prefix.total_network = htonl(static_cast<std::uint32_t>(length_size + header_size + payload_size));
    prefix.header_network = htonl(static_cast<std::uint32_t>(header_size));
    return true;
}

FrameStatus decode_request(std::string_view input, RequestFrame& frame)
{
    if (input.size() < length_size)
        return FrameStatus::incomplete;
    const auto total = read_network_length(input);
    if (total <= length_size || total > max_frame_size)
        return FrameStatus::invalid;

    constexpr auto prefix_size = 2 * length_size;
    if (input.size() < prefix_size)
        return FrameStatus::incomplete;
    const auto header_size = read_network_length(input.substr(length_size));
    if (header_size == 0 || header_size > total - length_size)
        return FrameStatus::invalid;

    const auto wire_size = length_size + total;
    if (input.size() < wire_size)
        return FrameStatus::incomplete;

    RequestFrame decoded;
    const auto payload_size = total - length_size - header_size;
    if (!decoded.header.ParseFromArray(input.data() + prefix_size, static_cast<int>(header_size)) ||
        decoded.header.service_name().empty() || decoded.header.method_name().empty() ||
        decoded.header.args_size() != payload_size)
        return FrameStatus::invalid;

    decoded.payload = input.substr(prefix_size + header_size, payload_size);
    decoded.consumed = wire_size;
    frame = std::move(decoded);
    return FrameStatus::complete;
}

std::optional<std::uint32_t> decode_response_size(std::uint32_t network_length)
{
    const auto size = ntohl(network_length);
    if (size > max_frame_size)
        return std::nullopt;
    return size;
}

bool encode_response(const google::protobuf::MessageLite& response, std::string& frame)
{
    if (response.ByteSizeLong() > max_frame_size)
        return false;

    frame.assign(length_size, '\0');
    if (!response.AppendToString(&frame))
        return false;
    const auto network_length = htonl(static_cast<std::uint32_t>(frame.size() - length_size));
    std::memcpy(frame.data(), &network_length, length_size);
    return true;
}

}  // namespace krpc_protocol
