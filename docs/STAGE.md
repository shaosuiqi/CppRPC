# 已审查的发布阶段

Stage: 02

保留基础工程、冒烟测试、原版 GPL-3.0 和阶段学习记录。增加基于 Krpc 调整的应用初始化、配置读取和日志生命周期模块，以及对应构建和测试。

2026-12-07 的修改保留 `KrpcApplication`、`Krpcconfig` 和 `KrpcLogger` 的类名与公开方法。修复配置长行、错误退出及部分更新，初始化增加用法诊断，日志包装按活动实例共同管理 glog。glog 为外部依赖。 [Krpc 来源和构建](../README.md) · [详细修改](learning/Day02_Application_Config.md)
