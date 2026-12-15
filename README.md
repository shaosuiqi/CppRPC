# CppRPC

CppRPC 是基于 Krpc 的 C++20 RPC 学习与二次开发项目。当前发布可构建应用初始化、键值配置、glog 日志、Linux TCP Socket 传输、Protobuf 帧编解码、同步 RPC 客户端和服务端动态分发。各阶段通过对应构建和测试后发布。 [阶段范围](docs/STAGE.md)

## 构建和测试

需要支持 C++20 的编译器、CMake 3.20 以上版本、glog 0.6 以上版本及 Protobuf 3.21 以上版本。启用测试时需要 Python 3。在 Ubuntu 24.04 可通过软件包安装 `build-essential`、`cmake`、`libgoogle-glog-dev`、`libprotobuf-dev`、`protobuf-compiler` 和 `python3`。

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
ctest --test-dir build/release --output-on-failure
```

配置使用 `key=value` 格式，通过 `-i <config-file>` 传给 `KrpcApplication::Init`。测试覆盖空白、CRLF、长行、配置错误、单例和日志生命周期。 [源码学习笔记](docs/learning/Day02_Application_Config.md)

TCP 层提供非阻塞 IPv4 建连、带截止时间的收发，以及提前 EOF 和写端关闭处理。测试通过本机回环连接验证分段数据、短写、I/O 超时和 SIGPIPE 抑制。 [TCP Socket 学习笔记](docs/learning/Day03_TCP_Socket.md)

协议编解码保留 Krpc 的请求总长、协议头长度、Protobuf 头、业务字节的顺序，以及响应长度加消息的格式。构建时用 protoc 生成传输头。测试覆盖逐字节拆分、连续帧、长度不一致及上下限。 [协议学习笔记](docs/learning/Day04_Protobuf_Protocol.md)

## RPC 客户端

链接 CMake 目标 `krpc_channel`，为业务协议生成 Protobuf Stub。将回环或服务端的 IPv4 地址和端口加入配置：

```ini
rpcserverip=127.0.0.1
rpcserverport=8000
```

先调用 `KrpcApplication::Init(argc, argv)`，再创建 `KrpcChannel channel` 并传给业务 Stub。也可以直接用 `KrpcChannel::Endpoint` 指定目标地址。调用是同步的，通过 Protobuf `RpcController` 查询失败。回环测试用生成的 Stub 验证完整收发、截断、超时和报文校验。 [客户端学习笔记](docs/learning/Day05_KrpcChannel.md)

## RPC 服务端

链接 `krpc_provider`，继承 Protobuf 生成的服务类并实现业务方法。启动时通过 `provider.NotifyService(new MyService)` 注册，服务对象交由 `KrpcProvider` 管理。业务方法应在返回前调用一次 `done->Run()`。

调用方负责接受 TCP 连接。每次 `provider.ServeOne(fd, deadline)` 在已连接的套接字上处理一帧，`deadline` 为 `std::chrono::steady_clock` 的绝对时间点。返回 `false` 时由调用方关闭连接。回环测试演示了 `Echo` 与 `Size` 的动态选择及异常处理。 [服务端示例与测试](tests/krpc_provider_test.cc) · [源码学习笔记](docs/learning/Day06_KrpcProvider.md)

## 来源与许可证

Krpc 原版来源为维护者提供的 `Krpc-main(1).zip`，SHA-256 为 `c0f0231be1abda3ec869f8c164cfe4e018d56a74552d4bc7a2a02a9ded61d6c6`。保留原版类名与关键接口，初始化、配置、日志生命周期、TCP Socket、分帧、客户端和服务端的适配记录在阶段说明。原始 GPL-3.0 许可证随本仓库保留。glog 通过外部依赖安装，适用 BSD-3-Clause。 [许可证](LICENSE) · [glog 上游](https://github.com/google/glog) · [Protobuf BSD-3-Clause 许可证](https://github.com/protocolbuffers/protobuf/blob/v21.12/LICENSE)
