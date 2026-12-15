#pragma once

#include "Krpcchannel.h"

#include <arpa/inet.h>
#include <chrono>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>

namespace krpc_test_support {
inline void check(bool condition, const char* message)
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
        check(krpc_transport::wait_socket(fd_.get(), POLLIN, krpc_transport::Clock::now() + std::chrono::seconds(5)),
              "no client reached the loopback server");
        return Fd(::accept4(fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
    }

private:
    Fd fd_{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    sockaddr_in address_{};
};

}  // namespace krpc_test_support
