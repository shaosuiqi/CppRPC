#include "KrpcProtocol.h"
#include "Krpcapplication.h"
#include "Krpcchannel.h"
#include "channel_echo.pb.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using krpc_test::EchoRequest;
using krpc_test::EchoResponse;
using krpc_test::EchoService;

void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

class Fd
{
public:
    explicit Fd(int fd) : fd_(fd) { check(fd_ >= 0, "could not open loopback socket"); }
    ~Fd() { ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }

private:
    int fd_;
};

class RecordingController final : public google::protobuf::RpcController
{
public:
    void Reset() override { error_.clear(); }
    bool Failed() const override { return !error_.empty(); }
    std::string ErrorText() const override { return error_; }
    void SetFailed(const std::string& reason) override { error_ = reason; }
    void StartCancel() override {}
    bool IsCanceled() const override { return false; }
    void NotifyOnCancel(google::protobuf::Closure*) override {}

private:
    std::string error_;
};

class Completion final : public google::protobuf::Closure
{
public:
    void Run() override { ++calls; }
    int calls = 0;
};

class Listener
{
public:
    Listener()
    {
        address_.sin_family = AF_INET;
        address_.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(::bind(fd_.get(), reinterpret_cast<const sockaddr*>(&address_), sizeof(address_)) == 0,
              "could not bind loopback socket");
        check(::listen(fd_.get(), 1) == 0, "could not listen on loopback");
        socklen_t size = sizeof(address_);
        check(::getsockname(fd_.get(), reinterpret_cast<sockaddr*>(&address_), &size) == 0,
              "could not read assigned port");
    }

    KrpcChannel::Endpoint endpoint() const
    {
        return {address_.sin_addr.s_addr, ntohs(address_.sin_port)};
    }

    Fd accept() const
    {
        check(krpc_transport::wait_socket(fd_.get(), POLLIN, krpc_transport::Clock::now() + 5s),
              "no client reached the loopback server");
        return Fd(::accept4(fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
    }

private:
    Fd fd_{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    sockaddr_in address_{};
};

void verify_request(int fd, krpc_transport::Deadline deadline)
{
    std::uint32_t total_network = 0;
    constexpr auto prefix_size = sizeof(total_network);
    check(krpc_transport::recv_exact(fd, reinterpret_cast<char*>(&total_network), prefix_size, deadline)
              == prefix_size,
          "request length missing");
    const auto length = ntohl(total_network);
    check(length > 0 && length <= krpc_protocol::max_frame_size, "invalid request length");
    std::string frame(prefix_size + length, '\0');
    for (std::size_t index = 0; index < prefix_size; ++index)
        frame[index] = reinterpret_cast<const char*>(&total_network)[index];
    check(krpc_transport::recv_exact(fd, frame.data() + prefix_size, length, deadline) == length,
          "request body missing");
    krpc_protocol::RequestFrame decoded;
    check(krpc_protocol::decode_request(frame, decoded) == krpc_protocol::FrameStatus::complete
              && decoded.consumed == frame.size(), "invalid request frame");
    check(decoded.header.service_name() == "EchoService" && decoded.header.method_name() == "Echo",
          "stub descriptor did not select the expected method");
    EchoRequest request;
    check(request.ParseFromArray(decoded.payload.data(), static_cast<int>(decoded.payload.size()))
              && request.text() == std::string("ping\0pong", 9), "request payload changed");
}

void configure_loopback(std::uint16_t port)
{
    std::unique_ptr<std::FILE, decltype(&std::fclose)> config(std::tmpfile(), &std::fclose);
    check(config != nullptr, "could not open a temporary configuration");
    check(std::fprintf(config.get(), "rpcserverip=127.0.0.1\nrpcserverport=%u\n", unsigned(port)) > 0
              && std::fflush(config.get()) == 0, "could not write configuration");
    std::rewind(config.get());
    auto path = "/proc/self/fd/" + std::to_string(::fileno(config.get()));
    char name[] = "krpc_channel_test";
    char option[] = "-i";
    char* argv[] = {name, option, path.data(), nullptr};
    KrpcApplication::Init(3, argv);
}

enum class Reply { valid, short_header, short_body, oversized, malformed, no_response };

void reply(int fd, krpc_transport::Deadline deadline, Reply mode)
{
    if (mode == Reply::no_response)
    {
        char unused;
        check(krpc_transport::recv_exact(fd, &unused, 1, deadline) == 0,
              "client did not close after timing out");
        return;
    }

    std::string bytes;
    if (mode == Reply::valid)
    {
        EchoResponse response;
        response.set_text("pong");
        check(krpc_protocol::encode_response(response, bytes), "could not encode reply");
    }
    else
    {
        const auto length = mode == Reply::oversized ? krpc_protocol::max_frame_size + 1 : 8;
        const auto network_length = htonl(static_cast<std::uint32_t>(length));
        bytes.assign(reinterpret_cast<const char*>(&network_length), sizeof(network_length));
        if (mode == Reply::short_header)
            bytes.resize(2);
        else if (mode == Reply::short_body)
            bytes += "short";
        else if (mode == Reply::malformed)
            bytes.append("\x0a\x02ok\x0a\x05" "ab", 8);
    }
    iovec segments[] = {{bytes.data(), bytes.size()}};
    check(krpc_transport::write_all(fd, segments, deadline), "could not send reply");
}

void exercise_call(Reply mode, std::string_view expected_error, bool configured = false)
{
    const Listener listener;
    auto server = std::async(std::launch::async, [&] {
        const auto connection = listener.accept();
        const auto deadline = krpc_transport::Clock::now() + 5s;
        verify_request(connection.get(), deadline);
        reply(connection.get(), deadline, mode);
    });

    if (configured)
        configure_loopback(listener.endpoint().port);
    auto channel = configured ? std::make_unique<KrpcChannel>()
                              : std::make_unique<KrpcChannel>(listener.endpoint());
    EchoService::Stub stub(channel.get());
    EchoRequest request;
    request.set_text("ping\0pong", 9);
    EchoResponse response;
    response.set_text("previous");
    RecordingController controller;
    Completion completion;
    stub.Echo(&controller, &request, &response, &completion);
    server.get();

    check(completion.calls == 1, "callback must run exactly once");
    if (expected_error.empty())
    {
        check(!controller.Failed() && response.text() == "pong", "RPC response did not reach caller");
    }
    else
    {
        check(controller.Failed() && controller.ErrorText().find(expected_error) != std::string::npos,
              "RPC failure did not report the expected error");
        check(controller.ErrorText().find("Remote result unknown") != std::string::npos,
              "failures after dispatch must report uncertain execution");
        check(mode == Reply::malformed ? response.text().empty() : response.text() == "previous",
              "partially received or parsed data escaped the channel");
    }
}

void exercise_invalid_call()
{
    KrpcChannel channel(KrpcChannel::Endpoint{});
    EchoService::Stub stub(&channel);
    EchoRequest request;
    EchoResponse response;
    RecordingController controller;
    Completion completion;
    stub.Echo(&controller, &request, &response, &completion);
    check(completion.calls == 1 && controller.Failed() && controller.ErrorText().find("No endpoint") == 0,
          "missing endpoint should fail before sending and complete once");

    Completion without_controller;
    stub.Echo(nullptr, &request, &response, &without_controller);
    check(without_controller.calls == 1, "missing controller must not prevent completion");
}
}  // namespace

int main(int argc, char** argv)
{
    try
    {
        exercise_invalid_call();
        exercise_call(Reply::valid, "");
        if (argc == 2 && std::string_view(argv[1]) == "--configured")
            exercise_call(Reply::valid, "", true);
        exercise_call(Reply::short_header, "header incomplete");
        exercise_call(Reply::short_body, "body incomplete");
        exercise_call(Reply::oversized, "frame limit");
        exercise_call(Reply::malformed, "not a valid Protobuf");
        exercise_call(Reply::no_response, "Timed out reading response header");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
