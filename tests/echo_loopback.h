#pragma once

#include "KrpcProtocol.h"
#include "Krpcapplication.h"
#include "channel_echo.pb.h"
#include "loopback.h"

#include <cstdio>
#include <memory>
#include <thread>

namespace krpc_test_support {
using krpc_transport::Deadline;
using krpc_transport::Clock;

inline void configure(std::uint16_t port, const std::string& threads, const std::string& extra = {})
{
    const auto close_file = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> config(std::tmpfile(), close_file);
    check(config != nullptr, "could not create temporary config");
    std::string data = "rpcserverip=127.0.0.1\nrpcserverport=" + std::to_string(port) + "\n";
    if (!threads.empty())
        data += "rpciothreads=" + threads + "\n";
    data += extra;
    check(std::fwrite(data.data(), 1, data.size(), config.get()) == data.size() &&
              std::fflush(config.get()) == 0, "could not write config");
    const auto path = "/proc/self/fd/" + std::to_string(::fileno(config.get()));
    KrpcApplication::GetConfig().LoadConfigFile(path.c_str());
}

inline std::string request_frame(const std::string& text)
{
    krpc_test::EchoRequest request;
    request.set_text(text);
    const auto payload = request.SerializeAsString();
    krpc_protocol::RequestPrefix prefix{};
    std::string header;
    check(krpc_protocol::encode_request_header("EchoService", "Echo", payload.size(), prefix, header),
          "could not encode header");
    std::string wire(reinterpret_cast<const char*>(&prefix.total_network), sizeof(prefix.total_network));
    wire.append(reinterpret_cast<const char*>(&prefix.header_network), sizeof(prefix.header_network));
    return wire + header + payload;
}

inline void send_bytes(int fd, std::string bytes, Deadline deadline)
{
    iovec part{bytes.data(), bytes.size()};
    check(krpc_transport::write_all(fd, {&part, 1}, deadline), "could not send request");
}

inline int read_reply(int fd, const std::string& expected, Deadline deadline)
{
    std::uint32_t length = 0;
    check(krpc_transport::recv_exact(fd, reinterpret_cast<char*>(&length), sizeof(length), deadline)
              == sizeof(length), "response length unavailable");
    const auto size = krpc_protocol::decode_response_size(length);
    check(size.has_value(), "invalid response length");
    std::string bytes(*size, '\0');
    check(krpc_transport::recv_exact(fd, bytes.data(), bytes.size(), deadline) == *size, "short response");
    krpc_test::EchoResponse response;
    check(response.ParseFromString(bytes), "invalid response");
    const auto& text = response.text();
    const auto separator = text.find('/');
    check(separator != std::string::npos && text.substr(separator + 1) == expected,
          "response order or connection mismatch");
    return std::stoi(text.substr(0, separator));
}

inline int connect_when_ready(KrpcChannel::Endpoint endpoint, Deadline deadline)
{
    while (Clock::now() < deadline)
    {
        const int fd = krpc_transport::connect_to(endpoint.ip, endpoint.port, deadline);
        if (fd >= 0)
            return fd;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("reactor did not start");
}

}  // namespace krpc_test_support
