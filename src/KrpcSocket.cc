#include "KrpcSocket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <limits>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

namespace krpc_transport {
namespace {

int close_failed_socket(int fd)
{
    const int error = errno;
    ::close(fd);
    errno = error;
    return -1;
}

}  // namespace

bool expired(Deadline deadline)
{
    if (Clock::now() < deadline)
        return false;
    errno = ETIMEDOUT;
    return true;
}

bool wait_socket(int fd, short events, Deadline deadline)
{
    if (fd < 0)
    {
        errno = EBADF;
        return false;
    }
    for (;;)
    {
        const auto now = Clock::now();
        if (now >= deadline)
        {
            errno = ETIMEDOUT;
            return false;
        }
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        const int timeout = remaining.count() > INT_MAX ? INT_MAX : static_cast<int>(remaining.count());
        pollfd watched{fd, events, 0};
        const int result = ::poll(&watched, 1, timeout);
        if (result > 0)
        {
            if (watched.revents & POLLNVAL)
            {
                errno = EBADF;
                return false;
            }
            return !expired(deadline);
        }
        if (result < 0 && errno != EINTR)
            return false;
    }
}

int connect_to(std::uint32_t ip, std::uint16_t port, Deadline deadline)
{
    if (expired(deadline))
        return -1;

    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    const int nodelay = 1;
    if (::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) < 0)
        return close_failed_socket(fd);

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = ip;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
        return fd;
    if ((errno != EINPROGRESS && errno != EINTR) || !wait_socket(fd, POLLOUT, deadline))
        return close_failed_socket(fd);

    int error = 0;
    socklen_t size = sizeof(error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0)
        return close_failed_socket(fd);
    if (error != 0)
    {
        errno = error;
        return close_failed_socket(fd);
    }
    return fd;
}

ssize_t recv_exact(int fd, char* buffer, std::size_t size, Deadline deadline)
{
    if (size > static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()))
    {
        errno = EINVAL;
        return -1;
    }

    std::size_t received = 0;
    while (received < size)
    {
        if (expired(deadline))
            return -1;
        const ssize_t count = ::recv(fd, buffer + received, size - received, MSG_DONTWAIT);
        if (count == 0)
            break;
        if (count < 0)
        {
            if (errno == EINTR || ((errno == EAGAIN || errno == EWOULDBLOCK) &&
                                  wait_socket(fd, POLLIN, deadline)))
                continue;
            return -1;
        }
        received += static_cast<std::size_t>(count);
    }
    return static_cast<ssize_t>(received);
}

bool write_all(int fd, std::span<iovec> segments, Deadline deadline)
{
    while (!segments.empty())
    {
        if (segments.front().iov_len == 0)
        {
            segments = segments.subspan(1);
            continue;
        }
        if (expired(deadline))
            return false;

        msghdr message{};
        message.msg_iov = segments.data();
        message.msg_iovlen = segments.size();
        const ssize_t count = ::sendmsg(fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (count < 0)
        {
            if (errno == EINTR || ((errno == EAGAIN || errno == EWOULDBLOCK) &&
                                  wait_socket(fd, POLLOUT, deadline)))
                continue;
            return false;
        }
        if (count == 0)
        {
            errno = EIO;
            return false;
        }

        // Skip completed iovecs and resume at the first byte the kernel did not send.
        auto sent = static_cast<std::size_t>(count);
        while (!segments.empty() && sent >= segments.front().iov_len)
        {
            sent -= segments.front().iov_len;
            segments = segments.subspan(1);
        }
        if (sent != 0)
        {
            auto& segment = segments.front();
            segment.iov_base = static_cast<char*>(segment.iov_base) + sent;
            segment.iov_len -= sent;
        }
    }
    return true;
}

}  // namespace krpc_transport
