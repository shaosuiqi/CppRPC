# CppRPC

CppRPC 是基于 Krpc 的 C++20 RPC 学习与二次开发项目。当前发布可构建应用初始化、键值配置、glog 日志、Linux TCP Socket 传输、Protobuf 帧编解码、同步 RPC 客户端、服务端动态分发、Muduo 主从 Reactor、独立业务线程池和 ZooKeeper 服务注册与发现。各阶段通过对应构建和测试后发布。 [阶段范围](docs/STAGE.md)

## 构建和测试

需要支持 C++20 的编译器、CMake 3.20 以上版本、glog 0.6 以上版本及 Protobuf 3.21 以上版本。启用测试时需要 Python 3。在 Ubuntu 24.04 可通过软件包安装 `build-essential`、`cmake`、`libgoogle-glog-dev`、`libprotobuf-dev`、`protobuf-compiler`、`libboost-dev`、`libzookeeper-mt-dev`、`libzookeeper-java`、`default-jre-headless` 和 `python3`。

服务端使用外部 Muduo v2.0.2。安装好 Muduo 头文件、`muduo_net` 和 `muduo_base` 后构建。自定义前缀可在配置命令中加 `-DCMAKE_PREFIX_PATH=/path/to/muduo`。 [Muduo v2.0.2 源码](https://github.com/chenshuo/muduo/releases/tag/v2.0.2) · [Muduo 版权与许可证](docs/MUDUO_LICENSE.md)

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
ctest --test-dir build/release --output-on-failure
```

配置使用 `key=value` 格式，通过 `-i <config-file>` 传给 `KrpcApplication::Init`。测试覆盖空白、CRLF、长行、配置错误、单例和日志生命周期。 [源码学习笔记](docs/learning/Day02_Application_Config.md)

TCP 层提供非阻塞 IPv4 建连、带截止时间的收发，以及提前 EOF 和写端关闭处理。测试通过本机回环连接验证分段数据、短写、I/O 超时和 SIGPIPE 抑制。 [TCP Socket 学习笔记](docs/learning/Day03_TCP_Socket.md)

协议编解码保留 Krpc 的请求总长、协议头长度、Protobuf 头、业务字节的顺序，以及响应长度加消息的格式。构建时用 protoc 生成传输头。测试覆盖逐字节拆分、连续帧、长度不一致及上下限。 [协议学习笔记](docs/learning/Day04_Protobuf_Protocol.md)

ZooKeeper 服务发现链接外部 `zookeeper_mt`，实测使用 Ubuntu 24.04 的 ZooKeeper 3.9.1 软件包。完整 CTest 会自动启动回环地址上的独立 Java ZooKeeper 进程，模拟短断线与会话过期，并在退出时清理测试进程和数据。若 Java 或 jar 安装在自定义目录，可在运行 CTest 前配置 `CPPRPC_JAVA` 和 `CPPRPC_ZOOKEEPER_JARS`。 [ZooKeeper 来源、许可证和 NOTICE](docs/ZOOKEEPER_LICENSE.md)

## RPC 客户端

链接 CMake 目标 `krpc_channel`，为业务协议生成 Protobuf Stub。将回环或服务端的 IPv4 地址和端口加入配置：

```ini
rpcserverip=127.0.0.1
rpcserverport=8000
```

先调用 `KrpcApplication::Init(argc, argv)`，再创建 `KrpcChannel channel` 并传给业务 Stub。也可以直接用 `KrpcChannel::Endpoint` 指定目标地址。调用是同步的，通过 Protobuf `RpcController` 查询失败。回环测试用生成的 Stub 验证完整收发、截断、超时和报文校验。 [客户端学习笔记](docs/learning/Day05_KrpcChannel.md)

## RPC 服务端

链接 `krpc_provider`，继承 Protobuf 生成的服务类并实现业务方法。启动时通过 `provider.NotifyService(new MyService)` 注册，服务对象交由 `KrpcProvider` 管理。业务方法应在返回前调用一次 `done->Run()`。

使用 Muduo 时，先调用 `KrpcApplication::Init(argc, argv)` 读取 IPv4 地址、端口及线程配置。随后在主循环线程构造 Provider、注册服务并调用 `provider.Run()`。本阶段的默认入口使用独立业务线程池，也可显式调用 `RunWithWorkers()`。一次运行使用一个 Provider 实例。

| 配置 | 默认值 | 有效范围 | 作用 |
|---|---|---|---|
| `rpciothreads` | 4 | 1–64 | 负责 TCP 收发和分帧的 I/O 线程数 |
| `rpcworkers` | 100 | 1–256 | 调用业务方法的工作线程数 |
| `rpcmaxoutstanding` | 4096 | 1–65536 | 全局在途请求上限，包含排队、执行和等待 I/O 回调的请求 |

例如在本机学习时可将以下配置追加到地址和端口之后。

```ini
rpciothreads=1
rpcworkers=2
rpcmaxoutstanding=8
```

不同连接可以并发调用同一服务实例，业务自行保护共享状态。每条连接依次处理请求。超过上限时关闭超额请求所在的连接。客户端应按调用失败处理，重试前先确认业务是否幂等。调用 `Quit()` 后停止接收新业务，等待已接纳的工作完成并由 I/O 循环处理结果。业务方法须能自行返回，退出不保证对端已收到缓冲中的全部字节。 [线程池说明与实测](docs/learning/Day08_Worker_Pool.md) · [并发回环测试](tests/krpc_worker_test.cc)

如需观察同步业务直接占用 I/O 线程的行为，可单独使用 `provider.RunReactor()`。该入口适用于短小的同步方法。 [Reactor 学习笔记](docs/learning/Day07_Muduo_Reactor.md) · [线程归属测试](tests/krpc_reactor_test.cc)

自行接受 TCP 连接时，每次 `provider.ServeOne(fd, deadline)` 在已连接的套接字上处理一帧，`deadline` 为 `std::chrono::steady_clock` 的绝对时间点。返回 `false` 时由调用方关闭连接。回环测试演示了 `Echo` 与 `Size` 的动态选择及异常处理。 [服务端示例与测试](tests/krpc_provider_test.cc) · [源码学习笔记](docs/learning/Day06_KrpcProvider.md)

## ZooKeeper 服务注册与发现

在客户端和服务端配置中增加 ZooKeeper 地址。

```ini
zookeeperip=127.0.0.1
zookeeperport=2181
```

服务端调用 `provider.Run()`，在 `/<服务名>` 创建持久父节点，在 `/<服务名>/<IPv4:port>` 注册临时节点。节点数据是与路径一致的端点字符串。客户端默认 `KrpcChannel` 从注册列表选择有效端点并完成同步 RPC。当前阶段按请求键对节点数量取模，仍使用每次调用独立连接。仅配置本机地址与端口时继续使用固定地址。显式端点构造函数及 `RunWithWorkers()` 可用于不接入注册发现的测试。

`ZkClient` 管理会话和注册重试，`ZkServiceDiscovery` 通过一次性 Watcher 和刷新线程维护节点列表。成功查询到空列表与暂时查询失败有不同处理。断线期间可能使用上次成功读取的列表，RPC 错误仍由控制器报告。会话过期后重新连接、重新注册并重拉监听。业务环境应按需要配置会话参数、ACL 与认证，当前默认开放 ACL 仅用于本机学习和测试。 [源码笔记](docs/learning/Day09_ZooKeeper_Discovery.md) · [真实故障测试](tests/registry_test.py)

## 来源与许可证

Krpc 原版来源为维护者提供的 `Krpc-main(1).zip`，SHA-256 为 `c0f0231be1abda3ec869f8c164cfe4e018d56a74552d4bc7a2a02a9ded61d6c6`。保留原版类名与关键接口，初始化、配置、日志生命周期、TCP Socket、分帧、客户端和服务端的适配记录在阶段说明。原始 GPL-3.0 许可证随本仓库保留。glog 通过外部依赖安装，适用 BSD-3-Clause。 [许可证](LICENSE) · [glog 上游](https://github.com/google/glog) · [Protobuf BSD-3-Clause 许可证](https://github.com/protocolbuffers/protobuf/blob/v21.12/LICENSE)
