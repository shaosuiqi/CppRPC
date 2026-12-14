# Day 05 · KrpcChannel 客户端

## 模块和源码阅读顺序

1. [Krpcchannel.h](../../src/include/Krpcchannel.h) 定义同步客户端接口。生成的 Protobuf Stub 调用 `CallMethod`。`Endpoint` 约定 IPv4 地址使用网络字节序，端口使用主机字节序。
2. [Krpcchannel.cc](../../src/Krpcchannel.cc) 先从方法描述符读服务名与方法名，定位目标，再编码和执行一次请求。`SocketExchange::Transfer` 负责实际读写与响应校验。
3. 阅读当前工程的默认入口。在独立阶段工程，`src/KrpcChannelConfigured.cc` 在构造时读取 Day 02 的 `rpcserverip` 和 `rpcserverport`。完整本地工程的 `src/KrpcChannelDiscovery.cc` 仍调用 Krpc 已有的服务查询与连接池。
4. [KrpcSocket.cc](../../src/KrpcSocket.cc) 处理系统调用的短写、提前 EOF 和绝对截止时间。[KrpcProtocol.cc](../../src/KrpcProtocol.cc) 负责长度字段及帧编解码。
5. [channel_echo.proto](../../tests/channel_echo.proto) 和 [krpc_channel_test.cc](../../tests/krpc_channel_test.cc) 展示真实生成的 Stub 如何通过本机 TCP 发送并验收请求。

## 原版实现与本次调整

维护者提供的 Krpc 中已存在 `KrpcChannel::CallMethod`，通过服务发现获得地址、借出连接、分段发送帧、解析响应，再归还连接。现有本地基线还使用截止时间、连接租约、线程本地缓冲和共享协议编解码。

本次保留原调用签名、同步语义、Krpc 帧格式和四段 `iovec`。提取共同收发逻辑，让显式固定地址和本地原有服务发现都能使用它。固定地址模式按次建连，连接离开作用域时关闭。完整工程的租约只在收齐并成功解析响应后标记可复用，异常或截断时由租约关闭连接，避免后续调用读到上一次的残余数据。

本地基线的读错提示没有区分超时与提前 EOF，且直接解析可能在返回失败时留下部分字段。本次分别报告请求发送、响应头、响应体、超长帧与反序列化错误。完整帧无法解析时清空响应。网络短读未调用解析器，原响应保持原样。业务方应检查 `RpcController::Failed()` 再使用响应。

## 一次调用的路径

```mermaid
flowchart TD
    A["生成的 Stub 调用 CallMethod"] --> B["由方法描述符读取服务与方法名"]
    B --> C["解析目标地址"]
    C --> D["编码请求头与业务数据"]
    D --> E["在同一个截止时间内使用 TCP 连接"]
    E --> F["发送请求并读取响应长度"]
    F --> G["校验大小并读完响应体"]
    G --> H["解析 Protobuf"]
    C -- 无可用地址 --> I["报告调用错误"]
    E -- 建连或收发失败 --> I
    F -- 提前关闭或长度异常 --> I
    G -- 响应截断 --> I
    H -- 格式异常 --> I
    H -- 成功 --> J["写入响应并完成调用"]
    I --> K["设置 controller 失败并完成调用"]
```

- 完整本地工程的默认构造沿用已有的服务查询与连接租约。每次调用使用一个递增键进行选路，`memory_order_relaxed` 足以保证计数操作原子化，路由数据的可见性由原有模块管理。独立阶段用 IPv4 地址和端口验证同一个客户端，不需要已实现的 Provider。
- `Invoke` 将总长、头长、Protobuf 头、业务体分别传给 `write_all`。`thread_local` 缓冲用于复用内存并隔离调用线程。收发与错误处理返回后才调用 Closure，同一线程可在回调里开始下一次调用。
- `steady_clock` 的同一个 2.5 秒绝对时点覆盖固定地址建连或连接获取以及后续写、读。完整本地工程的服务查询和请求编码在截止时间计算前执行。发送开始后的失败无法证明远端是否已执行。由应用判断请求能否安全重试。
- `recv_exact` 在 EOF 时返回已读字节数，出错或超时时返回 `-1`，并用 `errno` 区分超时。拿到 4 字节长度后先查上限再分配响应缓冲。解析成功才把一条连接交还可复用集合。

## 验证

完整工程和独立阶段的 Debug 构建均通过。完整工程的 ZooKeeper 集成继续使用原有默认客户端，独立阶段另外用配置文件读出回环地址。客户端用例覆盖正常收发、缺少目标、空 Controller、截断响应头和响应体、超长响应、解析失败后清除部分字段、响应头超时和 Callback 只执行一次。用例自建回环响应端，通过同一个线协议核对 Stub 实际发送的服务名、方法名与二进制消息。

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
ctest --test-dir build/release -R '^krpc_channel$' --output-on-failure
```

## 面试练习

- **为何写成功仍可能得到超时？** 本地套接字接收发送数据，并不证明远端已完成业务或成功回包。对扣款等操作，应结合上层幂等设计判断能否重试。
- **收到响应长度的两个字节后 EOF 怎么处理？** 头少于四字节，不能安全求得响应长度，报告头截断。只有网络收齐并通过 Protobuf 解析的连接才可复用。
- **为什么整个通信使用同一截止时间？** 如果每个短读、短写都重置计时，一次调用的总等待时间可能持续延长。`steady_clock` 适合计算经过时间。
- **如何练习？** 在回环服务的测试用例里保留头部两个字节，然后把另外两个字节和响应体分开发送。用断言比较分段成功与关闭导致的截断错误。
