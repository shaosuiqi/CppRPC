#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <poll.h>
#include <span>
#include <sys/uio.h>

namespace krpc_transport {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

bool expired(Deadline deadline);

// Socket errors and hangups wake the caller so it can read EOF or inspect SO_ERROR.
bool wait_socket(int fd, short events, Deadline deadline);

// The caller owns the returned descriptor. IPv4 uses network order, port uses host order.
int connect_to(std::uint32_t ip, std::uint16_t port, Deadline deadline);

// EOF returns the bytes already read. A timeout or I/O error returns -1 and sets errno.
ssize_t recv_exact(int fd, char* buffer, std::size_t size, Deadline deadline);

// The iovecs are working storage and may be advanced after partial sends.
bool write_all(int fd, std::span<iovec> segments, Deadline deadline);

}  // namespace krpc_transport
