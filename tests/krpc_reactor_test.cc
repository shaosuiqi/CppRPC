#include "KrpcProtocol.h"
#include "Krpcapplication.h"
#include "Krpccontroller.h"
#include "Krpcprovider.h"
#include "channel_echo.pb.h"
#include "loopback.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using krpc_test_support::check;
using krpc_test_support::Fd;
using krpc_transport::Clock;
using krpc_transport::Deadline;

constexpr int clients = 12;
constexpr int messages = 3;

class ReactorEcho final : public krpc_test::EchoService
{
public:
    void Echo(google::protobuf::RpcController*, const krpc_test::EchoRequest* request,
              krpc_test::EchoResponse* response, google::protobuf::Closure* done) override
    {
        check(muduo::net::EventLoop::getEventLoopOfCurrentThread() != nullptr,
              "handler is outside the I/O loop");
        response->set_text(std::to_string(::gettid()) + "/" + request->text());
        done->Run();
    }
};

void configure(std::uint16_t port, const std::string& threads)
{
    const auto close_file = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> config(std::tmpfile(), close_file);
    check(config != nullptr, "could not create temporary config");
    std::string data = "rpcserverip=127.0.0.1\nrpcserverport=" + std::to_string(port) + "\n";
    if (!threads.empty())
        data += "rpciothreads=" + threads + "\n";
    check(std::fwrite(data.data(), 1, data.size(), config.get()) == data.size() &&
              std::fflush(config.get()) == 0, "could not write config");
    const auto path = "/proc/self/fd/" + std::to_string(::fileno(config.get()));
    KrpcApplication::GetConfig().LoadConfigFile(path.c_str());
}

std::string request_frame(const std::string& text)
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

void send_bytes(int fd, std::string bytes, Deadline deadline)
{
    iovec part{bytes.data(), bytes.size()};
    check(krpc_transport::write_all(fd, {&part, 1}, deadline), "could not send request");
}

int read_reply(int fd, const std::string& expected, Deadline deadline)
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

int connect_when_ready(KrpcChannel::Endpoint endpoint, Deadline deadline)
{
    while (Clock::now() < deadline)
    {
        const int fd = krpc_transport::connect_to(endpoint.ip, endpoint.port, deadline);
        if (fd >= 0)
            return fd;
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("reactor did not start");
}

int pipeline(int fd, int client, Deadline deadline)
{
    const auto tag = std::to_string(client) + "-";
    std::string batch;
    for (int seq = 0; seq < messages; ++seq)
        batch += request_frame(tag + std::to_string(seq));
    send_bytes(fd, std::move(batch), deadline);
    const auto tid = read_reply(fd, tag + "0", deadline);
    for (int seq = 1; seq < messages; ++seq)
        check(read_reply(fd, tag + std::to_string(seq), deadline) == tid, "connection changed I/O loop");
    return tid;
}

void exercise_clients(KrpcChannel::Endpoint endpoint, int loop_count, int main_tid)
{
    const auto deadline = Clock::now() + 6s;
    const Fd partial(connect_when_ready(endpoint, deadline));
    const auto frame = request_frame("fragment");
    send_bytes(partial.get(), frame.substr(0, 3), deadline);

    // Establish in order so the assignment sequence can be checked independently of completion order.
    std::vector<std::unique_ptr<Fd>> peers;
    for (int i = 0; i < clients; ++i)
        peers.push_back(std::make_unique<Fd>(krpc_transport::connect_to(endpoint.ip, endpoint.port, deadline)));

    std::promise<void> start;
    auto ready = start.get_future().share();
    std::vector<std::future<int>> calls;
    for (int i = 0; i < clients; ++i)
    {
        calls.push_back(std::async(std::launch::async, [&, i] {
            check(ready.wait_until(deadline) == std::future_status::ready, "clients did not start");
            return pipeline(peers[i]->get(), i, deadline);
        }));
    }
    start.set_value();
    std::vector<int> tids;
    for (auto& call : calls)
        tids.push_back(call.get());
    const std::set<int> loops(tids.begin(), tids.end());
    check(loops.size() == static_cast<std::size_t>(loop_count), "wrong number of I/O threads");
    check(!loops.contains(main_tid), "main loop ran a request");
    for (int i = loop_count; i < clients; ++i)
        check(tids[i] == tids[i % loop_count], "round-robin assignment changed");

    send_bytes(partial.get(), frame.substr(3), deadline);
    check(read_reply(partial.get(), "fragment", deadline) == tids[loop_count - 1],
          "partial frame resumed on the wrong loop");
    send_bytes(partial.get(), std::string(4, '\0'), deadline);
    char unused;
    check(krpc_transport::recv_exact(partial.get(), &unused, 1, deadline) == 0, "invalid length not closed");

    KrpcChannel channel(endpoint);
    krpc_test::EchoService::Stub stub(&channel);
    Krpccontroller controller;
    krpc_test::EchoRequest request;
    request.set_text("recovery");
    krpc_test::EchoResponse response;
    stub.Echo(&controller, &request, &response, nullptr);
    check(!controller.Failed() && response.text().ends_with("/recovery"), "new connection failed after bad frame");
    std::cout << "main=" << main_tid << " clients=" << clients << " replies=" << clients * messages
              << " I/O assignment:";
    for (int tid : tids)
        std::cout << ' ' << tid;
    std::cout << '\n';
}

void run_case(const std::string& setting, int expected)
{
    const auto endpoint = krpc_test_support::Listener().endpoint();
    configure(endpoint.port, setting);
    std::atomic<bool> stop{false};
    KrpcProvider provider;
    provider.NotifyService(new ReactorEcho);
    provider.WatchStop(stop);
    const int main_tid = ::gettid();
    auto clients_done = std::async(std::launch::async, [&] {
        try
        {
            exercise_clients(endpoint, expected, main_tid);
        }
        catch (...)
        {
            stop.store(true);
            throw;
        }
        stop.store(true);
    });
    provider.RunReactor();
    clients_done.get();
}

void invalid_setting(const std::string& setting)
{
    configure(krpc_test_support::Listener().endpoint().port, setting);
    KrpcProvider provider;
    try
    {
        provider.RunReactor();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("invalid I/O thread setting accepted");
}
}  // namespace

int main()
{
    try
    {
        invalid_setting("0");
        invalid_setting("65");
        invalid_setting("2x");
        run_case("1", 1);
        run_case("3", 3);
        run_case("", 4);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
