# 已审查的发布阶段

Stage: 09

保留基础工程、冒烟测试、原版 GPL-3.0 和阶段学习记录。增加基于 Krpc 调整的应用初始化、配置读取和日志生命周期模块，以及对应构建和测试。

2026-12-07 的修改保留 `KrpcApplication`、`Krpcconfig` 和 `KrpcLogger` 的类名与公开方法。修复配置长行、错误退出及部分更新，初始化增加用法诊断，日志包装按活动实例共同管理 glog。glog 为外部依赖。 [Krpc 来源和构建](../README.md) · [详细修改](learning/Day02_Application_Config.md)

2026-12-08 增加 Linux TCP Socket 层。沿用 Krpc 的分段发送和 MSG_NOSIGNAL 保护，统一截止时间，保留提前 EOF 前已读取的字节。阶段包含实际回环网络测试。 [TCP Socket 学习笔记](learning/Day03_TCP_Socket.md)

2026-12-10 增加独立 Protobuf 协议编解码。保留 Krpc 字段编号和线格式，将传输头切换为 MessageLite，把长度和字段一致性校验集中到编解码层。阶段包含字节兼容性与分帧测试。 [协议学习笔记](learning/Day04_Protobuf_Protocol.md)

2026-12-14 增加同步 `KrpcChannel` 与生成的 Protobuf Stub。公开阶段可使用固定 IPv4 地址独立工作，保留原版分段发送和协议，补齐响应错误诊断和回环验证。 [客户端学习笔记](learning/Day05_KrpcChannel.md)

2026-12-15 增加 `KrpcProvider` 服务注册、Protobuf 动态分发和单帧响应。沿用 Krpc 的服务表、方法表与消息原型，修复重复注册和回调完成判定。客户端与服务端回环测试覆盖两种返回类型。 [服务端学习笔记](learning/Day06_KrpcProvider.md)

2026-12-17 增加 Muduo 主从 Reactor 网络入口。沿用 Krpc 的连接回调、消息回调和默认 4 个 I/O 线程，验证线程归属、连续帧顺序、半帧等待和异常关闭。Muduo 与 Boost 作为外部依赖。 [Reactor 学习笔记](learning/Day07_Muduo_Reactor.md) · [Muduo 许可证](MUDUO_LICENSE.md) · [Boost 许可证](https://www.boost.org/LICENSE_1_0.txt)

2026-12-18 增加独立业务线程池。沿用 Krpc 的 Muduo ThreadPool、默认 100 个工作线程与 4096 的容量配置。将容量检查与预留放在同一临界区，统一限制在途请求。新增慢业务隔离、过载保护、异常恢复和退出排空测试。阶段工程使用固定监听地址，保留显式 Reactor 入口。 [业务线程池学习笔记](learning/Day08_Worker_Pool.md) · [测试代码](../tests/krpc_worker_test.cc)

2026-12-21 增加 ZooKeeper 服务注册与发现。复用 Krpc 的临时节点、每实例会话线程、一次性 Watcher 和独立刷新线程，修复重连事件合并、失败查询重试及注册确认的会话竞争。新增真实 ZooKeeper 测试覆盖节点变化、短断线、所有权冲突、ACL 失败恢复和会话过期。 [ZooKeeper 学习笔记](learning/Day09_ZooKeeper_Discovery.md) · [依赖许可](ZOOKEEPER_LICENSE.md)

## 来源与许可证

Krpc 原版来源为维护者提供的 `Krpc-main(1).zip`，SHA-256 为 `c0f0231be1abda3ec869f8c164cfe4e018d56a74552d4bc7a2a02a9ded61d6c6`。保留原版类名与关键接口，初始化、配置、日志生命周期、TCP Socket、分帧、客户端和服务端的适配记录在阶段说明。原始 GPL-3.0 许可证随本仓库保留。glog 通过外部依赖安装，适用 BSD-3-Clause。 [许可证](../LICENSE) · [glog 上游](https://github.com/google/glog) · [Protobuf BSD-3-Clause 许可证](https://github.com/protocolbuffers/protobuf/blob/v21.12/LICENSE)
