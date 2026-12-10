#include "KrpcProtocol.h"

#include <arpa/inet.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using krpc_protocol::FrameStatus;
using krpc_protocol::RequestFrame;

void check(bool result, const char* reason)
{
    if (!result)
        throw std::runtime_error(reason);
}

std::string network_bytes(std::uint32_t value)
{
    return std::string(reinterpret_cast<const char*>(&value), sizeof(value));
}

std::string wrap_request(std::string_view header, std::string_view payload)
{
    auto wire = network_bytes(htonl(krpc_protocol::length_size + header.size() + payload.size()));
    wire += network_bytes(htonl(header.size()));
    wire.append(header);
    wire.append(payload);
    return wire;
}

std::string make_request(std::string_view payload)
{
    krpc_protocol::RequestPrefix prefix{};
    std::string header;
    check(krpc_protocol::encode_request_header("S", "M", payload.size(), prefix, header),
          "Could not encode request header");
    return network_bytes(prefix.total_network) + network_bytes(prefix.header_network) +
           header + std::string(payload);
}

void test_wire_format()
{
    const std::string payload("\x00x", 2);
    const std::string header("\x0a\x01" "S" "\x12\x01" "M" "\x18\x02", 8);
    const auto wire = make_request(payload);
    check(wire == wrap_request(header, payload), "Krpc request bytes changed");
    check(wire.substr(0, 8) == std::string("\x00\x00\x00\x0e\x00\x00\x00\x08", 8),
          "Request lengths are not in network byte order");

    RequestFrame frame;
    check(krpc_protocol::decode_request(wire, frame) == FrameStatus::complete, "Known frame did not decode");
    check(frame.header.service_name() == "S" && frame.header.method_name() == "M" &&
              frame.header.args_size() == 2 && frame.payload == payload && frame.consumed == wire.size(),
          "Decoded request fields or payload differ");
}

void test_partial_and_multiple_frames()
{
    const auto first = make_request("first");
    const auto second = make_request("");
    RequestFrame frame;
    for (std::size_t length = 0; length < first.size(); ++length)
    {
        check(krpc_protocol::decode_request(std::string_view(first).substr(0, length), frame) ==
                  FrameStatus::incomplete && frame.consumed == 0,
              "Decoder consumed a partial frame");
    }

    const auto consecutive = first + second;
    auto unread = std::string_view(consecutive);
    check(krpc_protocol::decode_request(unread, frame) == FrameStatus::complete && frame.payload == "first",
          "First frame in a shared TCP buffer failed");
    unread.remove_prefix(frame.consumed);
    check(krpc_protocol::decode_request(unread, frame) == FrameStatus::complete && frame.payload.empty() &&
              frame.header.args_size() == 0 && frame.consumed == unread.size(),
          "Second frame with an empty payload failed");

    const auto next_partial = first + second.substr(0, second.size() - 1);
    unread = next_partial;
    check(krpc_protocol::decode_request(unread, frame) == FrameStatus::complete,
          "A partial next frame hid a complete frame");
    unread.remove_prefix(frame.consumed);
    check(krpc_protocol::decode_request(unread, frame) == FrameStatus::incomplete,
          "Partial second frame was consumed");
}

void test_invalid_requests()
{
    RequestFrame frame;
    frame.consumed = 99;
    const auto rejects = [&](std::string_view input) {
        check(krpc_protocol::decode_request(input, frame) == FrameStatus::invalid && frame.consumed == 99,
              "Decoder accepted invalid input or changed its output");
    };

    rejects(network_bytes(htonl(4)));
    rejects(network_bytes(htonl(krpc_protocol::max_frame_size + 1)));
    rejects(network_bytes(htonl(20)) + network_bytes(htonl(0)));
    rejects(network_bytes(htonl(20)) + network_bytes(htonl(17)));
    rejects(wrap_request("\x12\x01", ""));
    rejects(wrap_request("\x12\x01" "M", ""));
    rejects(wrap_request("\x0a\x01" "S", ""));
    const std::string_view claims_two = "\x0a\x01" "S" "\x12\x01" "M" "\x18\x02";
    rejects(wrap_request(claims_two, "x"));
    rejects(wrap_request(claims_two, "xyz"));

    krpc_protocol::RequestPrefix prefix{};
    std::string header;
    check(!krpc_protocol::encode_request_header("", "M", 0, prefix, header), "Accepted an empty service");
    check(!krpc_protocol::encode_request_header("S", "M", krpc_protocol::max_frame_size, prefix, header),
          "Encoder ignored header overhead at the frame limit");
    check(!krpc_protocol::encode_request_header("S", "M", krpc_protocol::max_frame_size + 1, prefix, header),
          "Encoder accepted an oversized payload");

    Krpc::RpcHeader sizing;
    sizing.set_service_name("S");
    sizing.set_method_name("M");
    sizing.set_args_size(krpc_protocol::max_frame_size - 32);
    const auto largest_payload = krpc_protocol::max_frame_size - krpc_protocol::length_size - sizing.ByteSizeLong();
    check(krpc_protocol::encode_request_header("S", "M", largest_payload, prefix, header) &&
              ntohl(prefix.total_network) == krpc_protocol::max_frame_size,
          "Encoder rejected the largest payload that fits");
    check(!krpc_protocol::encode_request_header("S", "M", largest_payload + 1, prefix, header),
          "Encoder accepted a payload one byte too large");
}

void test_response_and_size_limits()
{
    Krpc::RpcHeader payload;
    std::string wire;
    check(krpc_protocol::encode_response(payload, wire) && wire == std::string(4, '\0'),
          "Empty response changed the wire format");

    payload.set_service_name("S");
    payload.set_method_name("M");
    const std::string body = "\x0a\x01" "S" "\x12\x01" "M";
    check(krpc_protocol::encode_response(payload, wire) && wire == network_bytes(htonl(6)) + body,
          "Response body or length prefix changed");

    check(krpc_protocol::decode_response_size(0) == 0, "Zero size response was rejected");
    check(krpc_protocol::decode_response_size(htonl(krpc_protocol::max_frame_size)) ==
              krpc_protocol::max_frame_size,
          "Response at exactly the limit was rejected");
    check(!krpc_protocol::decode_response_size(htonl(krpc_protocol::max_frame_size + 1)),
          "Response over the limit was accepted");
    payload.mutable_service_name()->assign(krpc_protocol::max_frame_size, 'a');
    check(!krpc_protocol::encode_response(payload, wire), "Response encoder ignored the limit");

    RequestFrame frame;
    check(krpc_protocol::decode_request(network_bytes(htonl(krpc_protocol::max_frame_size)), frame) ==
              FrameStatus::incomplete,
          "Request at exactly the limit was rejected before the header arrived");
}

}  // namespace

int main()
{
    try
    {
        test_wire_format();
        test_partial_and_multiple_frames();
        test_invalid_requests();
        test_response_and_size_limits();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
