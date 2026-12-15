# Day 06 · KrpcProvider 如何把请求交给业务方法

## 从一次 Size 调用开始

客户端通过生成的 Stub 调用 `Size`，发送一个包含 `abc\0xyz` 的 `EchoRequest`。服务端从协议头得到 `EchoService` 和 `Size`。同一个服务还实现了 `Echo`，两种方法的请求类型相同，响应类型却分别为 `SizeResponse` 和 `EchoResponse`。测试检查 `Size` 返回 7，`Echo` 逐字节返回原文。嵌入的 NUL 也占一个字节。 [测试协议](../../tests/channel_echo.proto) · [回环用例](../../tests/krpc_provider_test.cc)

```mermaid
flowchart TD
    A["启动时 NotifyService 注册服务和方法"] --> B["接收 Krpc 请求帧"]
    B --> C["decode_request 校验长度和协议头"]
    C --> D["FindMethod 查 service_map 与 method_map"]
    D --> E["Invoke 根据方法原型分配消息并解析请求"]
    E --> F["Service::CallMethod 调用业务实现"]
    F --> G{"同步执行 done 一次且控制器成功？"}
    G -- 是 --> H["encode_response 编码长度和响应体"]
    G -- 否 --> I["调用失败，由连接持有者结束本次通信"]
    C -- 非法帧 --> I
    D -- 查询失败 --> I
    E -- 解析失败 --> I
```

## 推荐源码阅读顺序

1. 先读 [Krpcprovider.h](../../src/include/Krpcprovider.h) 里的 `ServiceInfo` 和 `Target`。前者持有服务，后者只借用服务指针和方法描述符。
2. 在 [Krpcprovider.cc](../../src/Krpcprovider.cc) 中从 `NotifyService` 看到 `FindMethod`。注册时遍历 `GetDescriptor()->method(i)`。请求到达后按服务短名和方法名查两次表，未知名称直接失败。短名与 Krpc 客户端保持一致，因此不同包中的同名服务也会发生注册冲突。
3. 接着读 `Invoke`。`GetRequestPrototype(method).New()` 和 `GetResponsePrototype(method).New()` 为当前方法创建具体类型的消息。生成的 `Service::CallMethod` 按描述符选择业务函数。框架无需为每个业务方法手写分支。
4. 对照 [Krpccontroller.cc](../../src/Krpccontroller.cc) 与测试里的 `EchoImplementation`。`done->Run()` 记录业务完成。`NotifyOnCancel` 注册的通知也要在普通调用结束时执行。`Finish` 先取出并清空通知指针，再运行回调。现有同步协议没有远程取消帧。
5. 最后读 `ServeOne`。它借用已连接的套接字，按一个绝对截止时间读写一帧。调用方管理监听、接受和关闭连接。完整工程的 `src/KrpcProviderMuduo.cc` 由现有 `OnMessage` 解帧并复用相同的 `FindMethod` 和 `Invoke`。

## 原版行为和本次修复

Krpc 归档已经提供两级名称映射、消息原型、动态调用和响应回调。原版闭包保留请求与响应裸指针，执行后自删。此前的本地迁移使用了同步完成标志、智能指针和统一帧编码。本次继续使用这条同步调用路径。

| 观察 | 调整及验证 |
|---|---|
| 对同一个指针再次注册，原先的临时所有者会在拒绝时释放仍在表内的对象 | 先检查指针，再接管新对象。重复指针被拒绝后，两个方法仍能成功执行 |
| 同名的新对象与已注册对象有不同的生命周期 | `ServiceInfo` 持有 `unique_ptr`，注册失败释放新对象，Provider 析构时释放已注册对象。测试核对析构次数 |
| 布尔完成状态无法分辨一次和两次回调 | 统计本次 `Run` 次数。缺失、重复、控制器失败和业务异常均拒绝回包 |
| 控制器原先忽略服务端完成通知 | 由同步调用结束路径触发已注册的通知。测试检查成功和失败时的实际次数 |

## 生命周期与网络知识

- 服务在启动时注册，调用 `NotifyService(new MyService)` 后由 Provider 管理对象。处理请求期间服务表只读。请求、响应、控制器和 `done` 只在本次同步调用中有效。业务实现必须在返回前执行一次 `done->Run()`，不可把这些指针留给后台任务。
- `RequestFrame::payload` 是借用视图。`ServeOne` 会保留输入字符串直到调用完成。完整工程在推进 Muduo 缓冲区前复制业务体，异步投递给原有工作线程。
- 收到长度前缀后先检查 16 MiB 上限。`ServeOne` 返回 `false` 时，调用方需关闭连接。Krpc 响应格式没有独立的错误字段，失败时伪造空响应会与合法空消息混淆。收发截止时间不能抢占正在执行的同步业务函数。

## 实测与复现

2026-12-15 在 Ubuntu 24.04 上运行。完整工程 Debug 和 Release 各通过 CTest 8/8。独立阶段 Debug、Release 和 ASan + UBSan 各通过 6/6。TCP 回环验证两种返回类型。`socketpair` 验证截断长度、截断帧体、超长帧、未知服务或方法、非法业务消息以及四类业务完成错误。测试还检查失败后的对端没有收到响应字节。

在已安装依赖的独立阶段目录运行以下命令，查看本次服务端测试。

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
ctest --test-dir build/release -R '^krpc_provider$' --output-on-failure
```

## 面试问答与练习

- **如何确保解析的类型正确？** 先由注册信息取得方法描述符，再用对应的请求和响应原型创建消息。仅凭线上的字段无法唯一识别 Protobuf 消息类型。
- **为什么重复注册同一个地址需要特殊处理？** 构造第二个拥有同一指针的智能指针后，拒绝路径也会触发析构，原对象将被提前释放。
- **为什么要在业务函数返回后判断完成次数？** 调用期间可能遗漏或重复执行 Closure，也可能在完成后抛异常。统一检查可以避免把这些情况当成成功响应。
- **练习** 在 `call_stub` 中把载荷替换为一个空字符串，预测并核对 `Echo` 的空响应与 `Size` 的 0。再对比未知方法的失败路径，观察有效空帧与无回包的区别。
