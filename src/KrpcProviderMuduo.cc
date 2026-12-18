#include "Krpcprovider.h"
#include "KrpcProtocol.h"
#include "Krpcapplication.h"

#include <arpa/inet.h>
#include <charconv>
#include <functional>
#include <stdexcept>

int KrpcProvider::ConfigInt(const char* key, int fallback, int maximum)
{
    const auto text = KrpcApplication::GetConfig().Load(key);
    if (text.empty())
        return fallback;
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value < 1 || value > maximum)
        throw std::invalid_argument(std::string("invalid config: ") + key);
    return value;
}

muduo::net::InetAddress KrpcProvider::ListenAddress()
{
    const auto ip = KrpcApplication::GetConfig().Load("rpcserverip");
    const int port = ConfigInt("rpcserverport", 0, 65535);
    in_addr address_check{};
    if (port == 0 || inet_pton(AF_INET, ip.c_str(), &address_check) != 1)
        throw std::invalid_argument("invalid RPC listen address");
    return muduo::net::InetAddress(ip, port);
}

std::unique_ptr<muduo::net::TcpServer> KrpcProvider::CreateServer(const muduo::net::InetAddress& address)
{
    event_loop.assertInLoopThread();
    const int threads = ConfigInt("rpciothreads", 4, 64);
    auto server = std::make_unique<muduo::net::TcpServer>(&event_loop, address, "KrpcProvider");
    server->setConnectionCallback(std::bind(&KrpcProvider::OnConnection, this, std::placeholders::_1));
    server->setMessageCallback(std::bind(&KrpcProvider::OnMessage, this, std::placeholders::_1,
                                         std::placeholders::_2, std::placeholders::_3));
    server->setThreadNum(threads);
    return server;
}

void KrpcProvider::RunReactor()
{
    auto server = CreateServer(ListenAddress());
    dispatch_ = &KrpcProvider::DispatchDirect;
    server->start();
    event_loop.loop();
}

void KrpcProvider::WatchStop(const std::atomic<bool>& stop)
{
    event_loop.runEvery(0.05, [this, &stop] {
        if (stop.load(std::memory_order_relaxed))
            Quit();
    });
}

void KrpcProvider::OnConnection(const muduo::net::TcpConnectionPtr& conn)
{
    conn->getLoop()->assertInLoopThread();
    if (conn->connected())
    {
        conn->setTcpNoDelay(true);
        conn->setContext(false);
    }
}

void KrpcProvider::OnMessage(const muduo::net::TcpConnectionPtr& conn, muduo::net::Buffer* buffer,
                             muduo::Timestamp)
{
    conn->getLoop()->assertInLoopThread();
    if (!conn->connected())
        return;
    auto* in_flight = boost::any_cast<bool>(conn->getMutableContext());
    if (*in_flight)
    {
        if (buffer->readableBytes() > krpc_protocol::max_frame_size + krpc_protocol::length_size)
            conn->forceClose();
        return;
    }

    krpc_protocol::RequestFrame frame;
    const auto status = krpc_protocol::decode_request({buffer->peek(), buffer->readableBytes()}, frame);
    if (status == krpc_protocol::FrameStatus::incomplete)
        return;
    if (status == krpc_protocol::FrameStatus::invalid)
    {
        conn->forceClose();
        return;
    }

    const auto target = FindMethod(frame.header.service_name(), frame.header.method_name());
    if (!target)
    {
        conn->forceClose();
        return;
    }

    // The frame borrows the input buffer until dispatch returns.
    *in_flight = true;
    try
    {
        (this->*dispatch_)(conn, *target, frame.payload);
        buffer->retrieve(frame.consumed);
    }
    catch (...)
    {
        conn->forceClose();
    }
}

void KrpcProvider::DispatchDirect(const muduo::net::TcpConnectionPtr& conn, Target target,
                                  std::string_view payload)
{
    thread_local std::string output;
    if (!Invoke(target, payload, output))
    {
        conn->forceClose();
        return;
    }
    // Defer the next buffered request until the current input has been consumed.
    SendRpcResponse(conn, output);
}

void KrpcProvider::SendRpcResponse(const muduo::net::TcpConnectionPtr& conn, const std::string& output)
{
    conn->getLoop()->queueInLoop([this, conn, output] {
        conn->getLoop()->assertInLoopThread();
        constexpr auto max_output = 2 * krpc_protocol::max_frame_size;
        const bool sendable = conn->connected() && !output.empty() &&
                              conn->outputBuffer()->readableBytes() + output.size() <= max_output;
        if (sendable)
        {
            conn->send(output);
            *boost::any_cast<bool>(conn->getMutableContext()) = false;
        }
        else if (conn->connected())
        {
            conn->forceClose();
        }

        // Release before parsing the next buffered frame, even at limit 1.
        if (dispatch_ == &KrpcProvider::DispatchWorker)
            FinishTask();
        if (sendable && conn->inputBuffer()->readableBytes() != 0)
            OnMessage(conn, conn->inputBuffer(), muduo::Timestamp::now());
    });
}
