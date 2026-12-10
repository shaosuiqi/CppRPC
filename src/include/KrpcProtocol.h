#pragma once

#include "Krpcheader.pb.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace krpc_protocol {

inline constexpr std::size_t length_size = sizeof(std::uint32_t);
inline constexpr std::size_t max_frame_size = 16u * 1024u * 1024u;

struct RequestPrefix
{
    std::uint32_t total_network;
    std::uint32_t header_network;
};

enum class FrameStatus { incomplete, invalid, complete };

struct RequestFrame
{
    Krpc::RpcHeader header;
    // Borrowed from the input. Copy before advancing or reusing its buffer.
    std::string_view payload;
    std::size_t consumed = 0;
};

// Encode the fixed fields and serialized header. Send the payload as a separate segment.
bool encode_request_header(std::string_view service, std::string_view method, std::size_t payload_size,
                           RequestPrefix& prefix, std::string& header_bytes);

// Decode at most one frame. Leave the output untouched on incomplete or invalid input.
FrameStatus decode_request(std::string_view input, RequestFrame& frame);

std::optional<std::uint32_t> decode_response_size(std::uint32_t network_length);
bool encode_response(const google::protobuf::MessageLite& response, std::string& frame);

}  // namespace krpc_protocol
