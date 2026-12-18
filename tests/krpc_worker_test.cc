#include "Krpcprovider.h"
#include "echo_loopback.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <vector>

namespace {
using namespace std::chrono_literals;
using namespace krpc_test_support;

class WorkerEcho final : public krpc_test::EchoService
{
public:
    std::promise<int> entered;
    std::promise<void> resume;
    std::atomic<int> calls{0};

    void Echo(google::protobuf::RpcController*, const krpc_test::EchoRequest* request,
              krpc_test::EchoResponse* response, google::protobuf::Closure* done) override
    {
        check(!muduo::net::EventLoop::getEventLoopOfCurrentThread(), "handler ran in an I/O loop");
        ++calls;
        if (request->text() == "slow")
        {
            entered.set_value(::gettid());
            check(resume.get_future().wait_for(8s) == std::future_status::ready, "slow handler timed out");
        }
        if (request->text() == "throw")
            throw std::runtime_error("intentional test exception");
        response->set_text(std::to_string(::gettid()) + "/" + request->text());
        done->Run();
    }
};

void await_count(const KrpcProvider& provider, std::size_t count, Deadline deadline)
{
    while (provider.OutstandingRequests() != count)
    {
        check(Clock::now() < deadline, "unexpected outstanding count");
        std::this_thread::sleep_for(1ms);
    }
}

void expect_close(int fd, Deadline deadline)
{
    char byte;
    check(krpc_transport::recv_exact(fd, &byte, 1, deadline) == 0, "expected close without response");
}

struct Clients
{
    KrpcProvider& provider;
    WorkerEcho& service;
    KrpcChannel::Endpoint endpoint;
    Deadline deadline = Clock::now() + 6s;

    int connect() const { return connect_when_ready(endpoint, deadline); }
    void send(const Fd& fd, const std::string& text) const
    {
        send_bytes(fd.get(), request_frame(text), deadline);
    }

    int block_worker(const Fd& slow) const
    {
        auto started = service.entered.get_future();
        send(slow, "slow");
        check(started.wait_until(deadline) == std::future_status::ready, "worker did not start");
        return started.get();
    }
};

void isolation(const Clients& c)
{
    const Fd slow(c.connect());
    const auto first = c.block_worker(slow);
    const Fd fast(c.connect());
    c.send(fast, "fast");
    const auto second = read_reply(fast.get(), "fast", c.deadline);
    check(first != second, "fast call did not use a different worker");
    c.service.resume.set_value();
    check(read_reply(slow.get(), "slow", c.deadline) == first, "slow response mismatch");
    std::cout << "one I/O loop, two workers: slow=" << first << ", fast=" << second << '\n';
}

void overload(const Clients& c)
{
    const Fd slow(c.connect());
    const auto first = c.block_worker(slow);
    const Fd queued(c.connect());
    c.send(queued, "queued");
    await_count(c.provider, 2, c.deadline);

    std::vector<std::future<void>> rejected;
    for (int i = 0; i < 8; ++i)
    {
        rejected.push_back(std::async(std::launch::async, [&c] {
            const Fd extra(c.connect());
            c.send(extra, "excess");
            expect_close(extra.get(), c.deadline);
        }));
    }
    for (auto& request : rejected)
        request.get();
    check(c.provider.OutstandingRequests() == 2 && c.service.calls == 1, "capacity exceeded");
    c.service.resume.set_value();
    check(read_reply(slow.get(), "slow", c.deadline) == first, "slow response lost");
    check(read_reply(queued.get(), "queued", c.deadline) == first, "queued call lost");
    c.send(queued, "available");
    read_reply(queued.get(), "available", c.deadline);
    check(c.service.calls == 3, "rejected request reached business code");
    std::cout << "three I/O loops, one worker: running=1 queued=1 rejected=8 recovered=1\n";
}

void recovery(const Clients& c)
{
    const Fd client(c.connect());
    send_bytes(client.get(), request_frame("first") + request_frame("second") + request_frame("third"),
               c.deadline);
    for (const auto* text : {"first", "second", "third"})
        read_reply(client.get(), text, c.deadline);
    c.send(client, "throw");
    expect_close(client.get(), c.deadline);
    await_count(c.provider, 0, c.deadline);
    {
        const Fd gone(c.connect());
        c.block_worker(gone);
    }
    c.service.resume.set_value();
    await_count(c.provider, 0, c.deadline);
    const Fd retry(c.connect());
    c.send(retry, "retry");
    read_reply(retry.get(), "retry", c.deadline);
    check(c.service.calls == 6, "unexpected invocation count after recovery");
}

void drain(const Clients& c)
{
    const Fd slow(c.connect());
    c.block_worker(slow);
    const Fd queued(c.connect());
    c.send(queued, "queued");
    await_count(c.provider, 2, c.deadline);
    const Fd late(c.connect());
    c.provider.Quit();
    c.provider.Quit();
    c.send(late, "late");
    expect_close(late.get(), c.deadline);  // One free slot, but admission must be closed.
    c.service.resume.set_value();
    read_reply(slow.get(), "slow", c.deadline);
    read_reply(queued.get(), "queued", c.deadline);
    check(c.service.calls == 2, "shutdown lost work or accepted a late call");
    std::cout << "shutdown: drained=2 late=1 rejected\n";
}

std::string settings(int workers, int limit)
{
    return "rpcworkers=" + std::to_string(workers) + "\nrpcmaxoutstanding=" + std::to_string(limit) + "\n";
}

void run_case(int io, int workers, int limit, void (*exercise)(const Clients&))
{
    const auto endpoint = Listener().endpoint();
    configure(endpoint.port, std::to_string(io), settings(workers, limit));
    KrpcProvider provider;
    auto* service = new WorkerEcho;
    provider.NotifyService(service);
    auto clients = std::async(std::launch::async, [&] {
        try
        {
            exercise({provider, *service, endpoint});
        }
        catch (...)
        {
            provider.Quit();
            throw;
        }
        provider.Quit();
    });
    provider.RunWithWorkers();
    clients.get();
    check(provider.OutstandingRequests() == 0, "worker capacity leaked after shutdown");
}

void quit_before_loop()
{
    configure(Listener().endpoint().port, "1", settings(1, 2));
    KrpcProvider provider;
    provider.Quit();
    provider.RunWithWorkers();
    check(provider.OutstandingRequests() == 0, "unexpected work on cancelled startup");
    std::cout << "startup cancellation handled\n";
}

void invalid_settings(const std::string& extra)
{
    configure(Listener().endpoint().port, "1", extra);
    KrpcProvider provider;
    try
    {
        provider.RunWithWorkers();
    }
    catch (const std::invalid_argument&)
    {
        return;
    }
    throw std::runtime_error("invalid worker configuration accepted");
}
}  // namespace

int main()
{
    try
    {
        invalid_settings(settings(0, 2));
        invalid_settings(settings(257, 2));
        invalid_settings(settings(1, 0));
        invalid_settings(settings(1, 65537));
        invalid_settings("rpcworkers=1x\n");
        quit_before_loop();
        run_case(1, 2, 2, isolation);
        run_case(3, 1, 2, overload);
        run_case(1, 1, 1, recovery);
        run_case(1, 1, 3, drain);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
