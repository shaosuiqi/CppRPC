#include "KrpcSocket.h"

#include <algorithm>
#include <array>
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace {
using namespace std::chrono_literals;
using krpc_transport::Clock;

void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

class Socket
{
public:
    explicit Socket(int fd) : fd_(fd)
    {
        check(fd_ >= 0, "Could not open a test socket.");
    }

    Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    ~Socket()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }

    int get() const { return fd_; }

private:
    int fd_;
};

class Loopback
{
public:
    Loopback()
    {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = ip;
        check(::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
              "Could not bind an ephemeral TCP port.");
        socklen_t length = sizeof(address);
        check(::getsockname(listener_.get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
              "Could not read the bound TCP port.");
        port = ntohs(address.sin_port);
    }

    std::pair<Socket, Socket> connect() const
    {
        check(::listen(listener_.get(), 4) == 0, "Could not listen for a test connection.");
        Socket client(krpc_transport::connect_to(ip, port, Clock::now() + 2s));
        Socket peer(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC));
        return {std::move(client), std::move(peer)};
    }

    const std::uint32_t ip = htonl(INADDR_LOOPBACK);
    std::uint16_t port = 0;

private:
    Socket listener_{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
};

volatile std::sig_atomic_t observed_signal = 0;

void record_signal(int signal)
{
    observed_signal = signal;
}

class SignalHandler
{
public:
    explicit SignalHandler(int signal) : signal_(signal)
    {
        struct sigaction action{};
        action.sa_handler = record_signal;
        ::sigemptyset(&action.sa_mask);
        check(::sigaction(signal_, &action, &previous_) == 0, "Could not install the test signal handler.");
    }

    SignalHandler(const SignalHandler&) = delete;
    SignalHandler& operator=(const SignalHandler&) = delete;
    ~SignalHandler() { ::sigaction(signal_, &previous_, nullptr); }

private:
    int signal_;
    struct sigaction previous_{};
};

void test_connect()
{
    const Loopback endpoint;
    const int refused = krpc_transport::connect_to(endpoint.ip, endpoint.port, Clock::now() + 2s);
    const int refusal = errno;
    if (refused >= 0)
        ::close(refused);
    check(refused == -1 && refusal == ECONNREFUSED, "Connection to a port without a listener was accepted.");
    check(krpc_transport::connect_to(endpoint.ip, endpoint.port, Clock::now()) == -1 && errno == ETIMEDOUT,
          "Connect did not honor an expired deadline.");

    const auto [client, peer] = endpoint.connect();
    const int status_flags = ::fcntl(client.get(), F_GETFL);
    const int descriptor_flags = ::fcntl(client.get(), F_GETFD);
    check(status_flags >= 0 && (status_flags & O_NONBLOCK) != 0, "Connected socket is blocking.");
    check(descriptor_flags >= 0 && (descriptor_flags & FD_CLOEXEC) != 0, "Connected socket lacks CLOEXEC.");
    int nodelay = 0;
    socklen_t size = sizeof(nodelay);
    check(::getsockopt(client.get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, &size) == 0 && nodelay == 1,
          "Connected socket lacks TCP_NODELAY.");
}

void test_split_read_and_eof()
{
    const auto [client, peer] = Loopback{}.connect();
    auto deadline = Clock::now() + 2s;
    std::array<char, 5> first{'h', 'e', 'l', 'l', 'o'};
    iovec initial{first.data(), 2};
    check(krpc_transport::write_all(peer.get(), std::span(&initial, 1), deadline), "Could not send first fragment.");
    bool tail_sent = false;
    std::jthread sender([&] {
        std::this_thread::sleep_for(25ms);
        iovec remaining{first.data() + 2, 3};
        tail_sent = krpc_transport::write_all(peer.get(), std::span(&remaining, 1), deadline);
    });
    std::array<char, 5> read{};
    const auto count = krpc_transport::recv_exact(client.get(), read.data(), read.size(), deadline);
    sender.join();
    check(tail_sent && count == 5 && read == first, "Fragmented TCP data was not reconstructed.");

    iovec tail{first.data(), 2};
    check(krpc_transport::write_all(peer.get(), std::span(&tail, 1), deadline), "Could not send bytes before EOF.");
    check(::shutdown(peer.get(), SHUT_WR) == 0, "Could not half-close the peer.");
    const auto short_count = krpc_transport::recv_exact(client.get(), read.data(), read.size(), deadline);
    check(short_count == 2 && std::string_view(read.data(), 2) == "he", "EOF lost already-read data.");
    check(krpc_transport::recv_exact(client.get(), read.data(), read.size(), deadline) == 0,
          "The next read did not report EOF.");
}

void limit_buffer(int fd, int option, int bytes)
{
    check(::setsockopt(fd, SOL_SOCKET, option, &bytes, sizeof(bytes)) == 0, "Could not limit TCP buffering.");
}

void test_partial_write()
{
    const auto [client, peer] = Loopback{}.connect();
    limit_buffer(client.get(), SO_SNDBUF, 4096);
    std::string first(256 * 1024, '\0');
    for (std::size_t i = 0; i < first.size(); ++i)
        first[i] = static_cast<char>(i % 251);
    std::string second(first.rbegin(), first.rend());
    std::array<iovec, 5> segments{{{}, {first.data(), first.size()}, {}, {second.data(), second.size()}, {}}};
    const auto deadline = Clock::now() + 5s;
    bool sent = false;
    std::jthread writer([&] {
        sent = krpc_transport::write_all(client.get(), segments, deadline);
    });

    std::this_thread::sleep_for(25ms);
    std::string output(first.size() + second.size(), '\0');
    const auto count = krpc_transport::recv_exact(peer.get(), output.data(), output.size(), deadline);
    writer.join();
    check(sent && count == static_cast<ssize_t>(output.size()) && output == first + second,
          "Short sends lost, duplicated or reordered data.");
    check(segments[1].iov_len < first.size(), "The test never exercised advancing a partially sent iovec.");
}

void test_timeouts()
{
    const auto [client, peer] = Loopback{}.connect();
    SignalHandler handler(SIGUSR1);
    observed_signal = 0;
    const auto receiving_thread = ::pthread_self();
    std::jthread interruptions([receiving_thread] {
        for (int i = 0; i < 5; ++i)
        {
            std::this_thread::sleep_for(12ms);
            ::pthread_kill(receiving_thread, SIGUSR1);
        }
    });

    char byte{};
    auto start = Clock::now();
    auto result = krpc_transport::recv_exact(client.get(), &byte, 1, start + 120ms);
    auto elapsed = Clock::now() - start;
    const int read_error = errno;
    interruptions.join();
    check(observed_signal == SIGUSR1 && result == -1 && read_error == ETIMEDOUT &&
              elapsed >= 100ms && elapsed < 2s,
          "Receive wait did not retry signals within the original deadline.");

    limit_buffer(client.get(), SO_SNDBUF, 4096);
    std::string payload(512 * 1024, 'z');
    iovec pending{payload.data(), payload.size()};
    start = Clock::now();
    const bool wrote_all = krpc_transport::write_all(client.get(), std::span(&pending, 1), start + 100ms);
    elapsed = Clock::now() - start;
    const int write_error = errno;
    check(!wrote_all && write_error == ETIMEDOUT && elapsed >= 80ms && elapsed < 2s,
          "Backpressured TCP send did not time out.");
    check(pending.iov_len < payload.size() && ::recv(peer.get(), &byte, 1, MSG_DONTWAIT) == 1 && byte == 'z',
          "The timeout test did not observe a partially sent payload.");
}

void test_sigpipe()
{
    const auto [client, peer] = Loopback{}.connect();
    SignalHandler handler(SIGPIPE);
    observed_signal = 0;
    check(::shutdown(client.get(), SHUT_WR) == 0, "Could not close the sending half.");
    char ch = 'x';
    iovec data{&ch, 1};
    const bool sent = krpc_transport::write_all(client.get(), std::span(&data, 1), Clock::now() + 1s);
    const int error = errno;
    check(!sent && error == EPIPE && observed_signal == 0, "The failed write delivered SIGPIPE.");
}

}  // namespace

int main()
{
    try
    {
        test_connect();
        test_split_read_and_eof();
        test_partial_write();
        test_timeouts();
        test_sigpipe();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
