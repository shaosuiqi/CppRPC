# Day 07 · Muduo 主从 Reactor

## 一条只发了 3 字节的连接会挡住谁

本次测试先建立一条 TCP 连接，只发送 4 字节长度字段的前 3 字节，然后保持连接打开。另 12 条连接各连续发送 3 帧。等这 36 个响应全部按序返回，测试才补上第一条连接的剩余数据。即使只配置 1 个 I/O 线程，这个过程也能完成。

原因在 `OnMessage`。`decode_request` 返回 `incomplete` 时，回调直接返回。输入缓冲区保留已有字节，事件循环继续处理其他连接。下一次可读事件到来时再从同一缓冲区解析。这里如果调用同步的 `recv_exact` 等待剩余数据，唯一的 I/O 线程就会被占住。 [回环测试](../../tests/krpc_reactor_test.cc) · [网络入口](../../src/KrpcProviderMuduo.cc)

## 原版路径和本次适配

原版 Krpc 已经使用 `EventLoop`、`TcpServer`、`setThreadNum(4)`、`OnConnection` 和 `OnMessage`。此前的本地版本还提供 `rpciothreads`、每连接一个在途请求、回到连接所属循环发送和输出缓冲上限。本次保留这些机制，提取可以单独运行的网络入口，并验证线程归属。

- `CreateServer` 在创建 Provider 的线程配置监听地址、回调与线程数。`rpciothreads` 缺省为 4，范围为 1 到 64，错误值在绑定套接字之前被拒绝。
- 阶段版的 `Run()` 进入 `RunReactor()`。短小的同步业务由 `DispatchDirect` 在连接所属的 I/O 线程执行。完整工程的 `Run()` 继续沿用已有的服务注册与工作线程入口，两种入口共享网络回调。
- `OnConnection`、`OnMessage` 以及实际发送响应的任务都调用 `conn->getLoop()->assertInLoopThread()`。处于断开过程的连接停止处理新消息。
- `ServeOne` 仍可用于调用方自行接受连接、同步收发一帧的场景。使用 Muduo 时，Provider 应在运行主循环的线程中构造，同一线程同一时刻只创建一个 EventLoop。`WatchStop` 引用的停止标志必须比 Provider 活得更久。

## 从监听到响应

```mermaid
flowchart TD
    A["主 EventLoop 上的 Acceptor::handleRead"] --> B["TcpServer::newConnection"]
    B --> C["EventLoopThreadPool::getNextLoop 轮询选择"]
    C --> D["从循环 A 持有连接 1、3"]
    C --> E["从循环 B 持有连接 2、4"]
    D --> F["对应连接的 OnMessage"]
    E --> F
    F -- 数据不足 --> G["保留缓冲并返回，等待可读事件"]
    F -- 完整帧 --> H["FindMethod 与 Invoke"]
    H --> I["queueInLoop 投递给原连接的 EventLoop"]
    I --> J["send 并清除在途标志"]
    J -- 仍有缓存 --> F
```

图中以两个从循环为例。每条 TCP 连接在建立时选一次循环，后续请求沿用该连接的循环。

## 推荐阅读顺序

1. 从 [KrpcProvider 声明](../../src/include/Krpcprovider.h) 找到 `RunReactor`、`CreateServer` 和 `event_loop`。调用 `TcpServer::start` 时，Muduo 先启动 I/O 线程池，再在主循环监听。
2. 在 Muduo v2.0.2 的 `muduo/net` 目录读 `Acceptor.cc`、`TcpServer.cc`、`EventLoopThreadPool.cc`。主线程负责接受连接。`getNextLoop` 每次选取一个循环并推进下标，达到数组末尾后回到 0。 [Muduo 源码](https://github.com/chenshuo/muduo/tree/v2.0.2/muduo/net)
3. 阅读 `EventLoopThread.cc` 和 `TcpConnection.cc`。每个从线程在自己的线程函数中创建 EventLoop。`connectEstablished` 启用读事件。`handleRead` 把字节读进连接缓冲区，再触发消息回调。
4. 回到 [KrpcProviderMuduo.cc](../../src/KrpcProviderMuduo.cc)。`RequestFrame::payload` 借用输入缓冲，直接调用使用完视图才执行 `retrieve`。完整工程原有的异步投递路径在返回前先复制业务体。 [协议编解码](../../src/KrpcProtocol.cc)
5. 对照 `EventLoop.cc` 的 `runInLoop` 和 `queueInLoop`。前者在所属线程可立即执行，后者先排队。响应任务按值持有输出字节，当前帧消费完才可能继续解析下一帧。跨线程排队时 Muduo 通过 `eventfd` 唤醒目标循环。默认使用 epoll，设置 `MUDUO_USE_POLL` 可选择 poll。

## 一次实测

2026-12-17，Ubuntu 24.04，Muduo v2.0.2，独立阶段 Release。下表取自一次 `ctest -V`。测试服务把 Linux 线程 ID 放入测试响应，正式的 Krpc 帧格式保持原样。该轮主循环线程 ID 为 4121。

| I/O 线程配置 | 前几条并发连接对应的线程 ID | 12 条并发连接的分配 |
|---|---|---|
| 1 | 4123、4123、4123、4123 | 同一线程 12 条 |
| 3 | 4138、4139、4137、4138、4139、4137 | 每线程 4 条 |
| 默认 4 | 4154、4155、4156、4153、4154、4155、4156、4153 | 每线程 3 条 |

先建立的半帧连接占用了第一次轮询。测试按建连顺序记录结果，校验相同连接上的 3 个应答都来自同一个线程。每组还检查非法长度导致该连接关闭，以及新连接通过 Protobuf Stub 继续调用。线程 ID 会随运行变化。

完整工程 Debug、Release 和 ASan + UBSan 各通过 9/9。阶段版三种配置各通过 7/7。阶段 Release 的 Reactor 用例连续通过 30 轮，另用 poll 后端通过一次。运行这些命令可在配置好依赖的阶段工程中复现。

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel 4
ctest --test-dir build/release -R '^krpc_reactor$' -V
ctest --test-dir build/release -R '^krpc_reactor$' --repeat until-fail:30 --output-on-failure
MUDUO_USE_POLL=1 ctest --test-dir build/release -R '^krpc_reactor$' --output-on-failure
```

## 面试问答与练习

- **同一连接的多个请求会被轮流分配到不同 I/O 线程吗？** 轮询发生在 `newConnection`。建立后由 `TcpConnection` 保存所属循环，同一连接的可读、可写和关闭事件都回到这个循环。
- **为什么响应需要排队？** 协议响应没有请求 ID，服务端要保持顺序。排队把发送、清除在途状态和读取下一帧放到所属循环。当前帧先完成消费，可以避免同步回调重入同一帧。
- **半帧和慢业务有什么区别？** 半帧只需保留输入并返回。若在 `DispatchDirect` 里执行阻塞业务，同一个循环上的其他连接就要等它返回。
- **练习** 将测试中的 `run_case("3", 3)` 改为 `run_case("2", 2)`，预测 12 条连接的线程分布。对照日志确认每个从线程收到 6 条连接，再观察半帧连接属于哪个线程。
