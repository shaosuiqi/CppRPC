# Day 03 Linux TCP Socket

日期为 2026-12-08。学习目标是读懂非阻塞 TCP 建连和带截止时间的收发，能从返回值判断短读、正常 EOF、超时和系统错误。

## 从 Krpc 原版到当前实现

已核验的 Krpc 归档在 `KrpcChannel` 内循环调用 `recv` 和 `sendmsg`。发送端维护 iovec 游标，并用 `MSG_NOSIGNAL` 避免写端关闭时产生 SIGPIPE。连接池原版创建套接字并调用 `connect`。此阶段将本地已有的非阻塞适配收敛到 `src/KrpcSocket.cc`，让请求路径、连接池和回环测试使用同一份实现。原版来源、GPL-3.0 和适用版权声明随阶段保留。

## 1. 建连与文件描述符

阅读 `connect_to`。IPv4 地址使用网络字节序，端口由函数通过 `htons` 转换。创建文件描述符时启用 `SOCK_NONBLOCK` 和 `SOCK_CLOEXEC`，再配置 `TCP_NODELAY`。返回 `EINPROGRESS` 时等待可写，随后读取 `SO_ERROR` 确定连接结果。失败分支关闭文件描述符，并保留原始 `errno` 给调用方。成功返回的文件描述符由调用方负责关闭。

测试服务端用 `bind` 绑定本机回环地址和系统分配的端口，再 `listen`、`accept4`。在调用 `listen` 前连接同一个已绑定端口，可以实测 `ECONNREFUSED`。

## 2. 截止时间与短读

阅读 `wait_socket` 和 `recv_exact`。绝对截止时间基于 `steady_clock`，每次 `poll` 重试只使用剩余预算。被信号中断时重新计算，读写遇到 `EAGAIN` 时等待下一次就绪。事件包含挂断时也让下一次 I/O 获得实际的 EOF 或错误。

`recv_exact` 将多次成功读取累加到同一缓冲区。若对端先结束发送，返回已经读取的长度。直接 EOF 返回 0，超时或系统错误返回 -1。调用方比对目标长度即可知道数据是否完整。完整工程的请求路径会丢弃收发失败的连接租约。

## 3. 短写、背压和信号

阅读 `write_all`。Linux `sendmsg` 可以接收多段 iovec。部分写入后跳过已发送的段，并推进当前段的指针与剩余长度，避免重发已经写入内核的字节。发送缓冲满时等待 `POLLOUT`，沿用原来的截止时间。使用 `MSG_NOSIGNAL` 后，关闭写半边的错误仍通过 `EPIPE` 返回。

```mermaid
flowchart TD
    A[创建非阻塞 TCP 描述符] --> B[connect]
    B -->|建连进行中| C[poll 等待可写]
    C --> D[读取 SO_ERROR]
    B -->|立即成功| E[调用方持有描述符]
    D -->|建连成功| E
    E --> F[recv 或 sendmsg]
    F -->|部分成功| G[推进字节游标]
    G --> F
    F -->|暂时不可读写| H[按剩余时间等待]
    H -->|就绪| F
    H -->|超时| I[返回 ETIMEDOUT]
    F -->|EOF 或错误| J[交调用方处理连接]
```

## 验证与练习

独立阶段 Debug、Release 和 ASan/UBSan 各通过 CTest 3/3。Release 下的 Socket 测试连续十次通过。

- `tests/krpc_socket_test.cc` 通过真实 IPv4 回环连接验证成功建连、拒绝建连、分段读取、提前 EOF、短写和背压超时。测试使用小发送缓冲并校验完整字节序列，另外在等待期间发送信号，并检查关闭写半边时可收到 `EPIPE` 且无 SIGPIPE。
- 阶段工作区执行 `ctest --test-dir build/release -R krpc_socket --output-on-failure`。加上 `--repeat until-fail:10` 可以连续验证十轮。
- 推荐顺序为 `connect_to` → `wait_socket` → `recv_exact` → `write_all` → 回环测试。动手把测试里的发送缓冲改大，观察短写断言是否仍能覆盖游标推进。
- **面试问题。** 为什么连接可写后还要查 `SO_ERROR`？连接成功和失败都可能结束等待，`SO_ERROR` 给出最终状态。为什么超时重试不能重新计时？重置预算会让同一次操作的等待时间超过调用方承诺。为什么 EOF 需要返回已读长度？消费方需要知道流结束前有多少有用数据。
