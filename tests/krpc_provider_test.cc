#include "KrpcProtocol.h"
#include "Krpccontroller.h"
#include "Krpcprovider.h"
#include "channel_echo.pb.h"
#include "loopback.h"

#include <google/protobuf/stubs/callback.h>
#include <future>
#include <iostream>
#include <string_view>
#include <utility>

namespace {
using krpc_test::EchoRequest;
using krpc_test::EchoResponse;
using krpc_test::EchoService;
using krpc_test::SizeResponse;
using namespace krpc_test_support;
using namespace std::chrono_literals;

struct Counters
{
    int destroyed = 0;
    int calls = 0;
    int notifications = 0;
};

class EchoImplementation final : public EchoService
{
public:
    explicit EchoImplementation(Counters& counters) : counters_(counters) {}
    ~EchoImplementation() override { ++counters_.destroyed; }

    void Echo(google::protobuf::RpcController* controller, const EchoRequest* request,
              EchoResponse* response, google::protobuf::Closure* done) override
    {
        ++counters_.calls;
        controller->NotifyOnCancel(google::protobuf::NewCallback(this, &EchoImplementation::notify));
        response->set_text(request->text());
        if (request->text() == "missing")
            return;
        if (request->text() == "throw")
            throw std::runtime_error("handler failed");
        if (request->text() == "failed")
            controller->SetFailed("application rejected request");
        if (request->text() == "twice")
            done->Run();
        done->Run();
    }

    void Size(google::protobuf::RpcController*, const EchoRequest* request,
              SizeResponse* response, google::protobuf::Closure* done) override
    {
        ++counters_.calls;
        response->set_size(request->text().size());
        done->Run();
    }

private:
    void notify() { ++counters_.notifications; }
    Counters& counters_;
};

void expect_rejection(KrpcProvider& provider, google::protobuf::Service* service)
{
    try
    {
        provider.NotifyService(service);
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("unexpected service registration");
}

void call_stub(const KrpcProvider& provider, bool size_method)
{
    const Listener listener;
    auto server = std::async(std::launch::async, [&] {
        const auto connection = listener.accept();
        return provider.ServeOne(connection.get(), krpc_transport::Clock::now() + 5s);
    });
    KrpcChannel channel(listener.endpoint());
    EchoService::Stub stub(&channel);
    Krpccontroller controller;
    EchoRequest request;
    request.set_text("abc\0xyz", 7);
    if (size_method)
    {
        SizeResponse response;
        stub.Size(&controller, &request, &response, nullptr);
        check(response.size() == request.text().size(), "wrong response prototype or method");
    }
    else
    {
        EchoResponse response;
        stub.Echo(&controller, &request, &response, nullptr);
        check(response.text() == request.text(), "echo payload changed");
    }
    check(server.get() && !controller.Failed(), "loopback RPC failed");
}

void reject_frame(const KrpcProvider& provider, std::string frame)
{
    int sockets[2];
    check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0, "socketpair failed");
    const Fd client(sockets[0]);
    const Fd server(sockets[1]);
    const auto deadline = krpc_transport::Clock::now() + 2s;
    iovec segment{frame.data(), frame.size()};
    check(krpc_transport::write_all(client.get(), {&segment, 1}, deadline), "request write failed");
    check(::shutdown(client.get(), SHUT_WR) == 0, "request shutdown failed");
    check(!provider.ServeOne(server.get(), deadline), "invalid call succeeded");
    check(::shutdown(server.get(), SHUT_WR) == 0, "provider closed a borrowed socket");
    char byte;
    check(krpc_transport::recv_exact(client.get(), &byte, 1, deadline) == 0, "failure sent a response");
}

void check_invalid_request(const KrpcProvider& provider, std::string_view service,
                           std::string_view method, std::string_view payload)
{
    krpc_protocol::RequestPrefix prefix{};
    std::string header;
    check(krpc_protocol::encode_request_header(service, method, payload.size(), prefix, header),
          "could not construct request");
    std::string frame(reinterpret_cast<const char*>(&prefix.total_network), sizeof(prefix.total_network));
    frame.append(reinterpret_cast<const char*>(&prefix.header_network), sizeof(prefix.header_network));
    frame.append(header);
    frame.append(payload);
    reject_frame(provider, std::move(frame));
}

void exercise_provider()
{
    Counters counters;
    {
        KrpcProvider provider;
        expect_rejection(provider, nullptr);
        auto* service = new EchoImplementation(counters);
        provider.NotifyService(service);
        expect_rejection(provider, service);
        check(counters.destroyed == 0, "duplicate registration destroyed the live service");
        expect_rejection(provider, new EchoImplementation(counters));
        check(counters.destroyed == 1, "duplicate service name leaked the rejected service");

        reject_frame(provider, std::string(2, '\0'));  // Partial length.
        reject_frame(provider, std::string("\x00\x00\x00\x10x", 5));  // Truncated body.
        reject_frame(provider, std::string("\x01\x00\x00\x01", 4));  // Over the 16 MiB limit.
        check_invalid_request(provider, "Unknown", "Echo", "");
        check_invalid_request(provider, "EchoService", "Unknown", "");
        check_invalid_request(provider, "EchoService", "Echo", "\x0a\x03x");
        check(counters.calls == 0, "invalid request reached business logic");

        for (const auto* mode : {"missing", "twice", "failed", "throw"})
        {
            EchoRequest request;
            request.set_text(mode);
            check_invalid_request(provider, "EchoService", "Echo", request.SerializeAsString());
        }
        check(counters.calls == 4 && counters.notifications == 4, "failed call notification lost");

        call_stub(provider, false);
        call_stub(provider, true);
        check(counters.calls == 6 && counters.notifications == 5, "unexpected handler or notification count");
    }
    check(counters.destroyed == 2, "registered service was not released exactly once");
}
}  // namespace

int main()
{
    try
    {
        exercise_provider();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
