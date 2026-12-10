# 已审查的发布阶段

Stage: 04

保留基础工程、冒烟测试、原版 GPL-3.0 和阶段学习记录。增加基于 Krpc 调整的应用初始化、配置读取和日志生命周期模块，以及对应构建和测试。

2026-12-07 的修改保留 `KrpcApplication`、`Krpcconfig` 和 `KrpcLogger` 的类名与公开方法。修复配置长行、错误退出及部分更新，初始化增加用法诊断，日志包装按活动实例共同管理 glog。glog 为外部依赖。 [Krpc 来源和构建](../README.md) · [详细修改](learning/Day02_Application_Config.md)

2026-12-08 增加 Linux TCP Socket 层。沿用 Krpc 的分段发送和 MSG_NOSIGNAL 保护，统一截止时间，保留提前 EOF 前已读取的字节。阶段包含实际回环网络测试。 [TCP Socket 学习笔记](learning/Day03_TCP_Socket.md)

2026-12-10 增加独立 Protobuf 协议编解码。保留 Krpc 字段编号和线格式，将传输头切换为 MessageLite，把长度和字段一致性校验集中到编解码层。阶段包含字节兼容性与分帧测试。 [协议学习笔记](learning/Day04_Protobuf_Protocol.md)
