# Day 09 · ZooKeeper 服务注册与发现

## 从一次节点上线开始

两个服务实例使用同一个 Protobuf 服务名、不同 TCP 端口。它们分别持有自己的 ZooKeeper 会话，注册在同一个持久父节点下。客户端先订阅尚未创建的服务，随后真实服务启动，发现列表从空变成一个端点。再启动第二个实例，列表变成两个。一个实例正常退出，ZooKeeper 删除其临时节点，客户端重新读取列表。

```text
/EchoService                       持久节点
    /127.0.0.1:<port-a>            临时节点，属于 provider A 的会话
    /127.0.0.1:<port-b>            临时节点，属于 provider B 的会话
```

节点数据存放相应的 IPv4 地址与端口。服务注册本身只描述可用端点，实际 RPC 请求仍走 Krpc 的 TCP 协议、Muduo 连接和业务线程池。

## 原版 Krpc 与本次适配

原版 `Krpc-main(1).zip` 已经使用 `ZkClient` 封装 C 客户端，创建持久父节点和临时实例节点。`ServiceDiscovery` 还实现一次性 Watcher、独立刷新线程、节点变更后更新路由。原版使用全局会话状态，并会删除同名临时节点重新创建。此前完整工程已改成每个 ZkClient 独立会话、按所有权判断注册冲突、会话过期后重建句柄。今天保留这些逻辑。

将原版的订阅与刷新部分提取为 `ZkServiceDiscovery`。完整工程的 `ServiceDiscovery::GetTargetNode` 继续使用已有路由，并接收节点列表更新。阶段版通过列表选择有效地址并建立 TCP 连接，便于独立运行本日模块。哈希环和长连接池的学习与阶段验收安排在之后。

- `SessionWatcher` 收到会话事件时递增事件序号。会话处理中记录最后一次观察的序号，即使断线和重连在一次唤醒前连续到达，新的 CONNECTED 也会通知刷新。
- 发布注册记录时同时捕获会话事件序号和注册修订号。确认时如果会话已经变化，不能承认旧操作完成。
- `GetChildren` 在全部节点读取完成后才替换结果。成功无节点返回空列表，连接或权限错误返回失败，旧列表继续可用。通过 `Stat.dataLength` 确认固定缓冲区未截断端点数据。
- 一次性 Watcher 可能已经被消费，若重新查询失败，刷新线程在短暂等待后再次入队。首次查询可以在调用者线程同步执行，后续 Watch 刷新在独立刷新线程执行，回调只入队。

## 调用流程

```mermaid
flowchart TD
    A["KrpcProvider::Run"] --> B["ZkClient::Start / zookeeper_init"]
    B --> C["创建持久父节点和临时端点"]
    C --> D["WaitForRegistrations 确认"]
    E["KrpcChannel 发现服务"] --> F["ZkServiceDiscovery::GetNodes"]
    F --> G["zoo_wget_children 或 zoo_wexists"]
    G --> H["读取端点数据并更新节点列表"]
    J["子节点 / 父节点事件"] --> K["WatcherCallback"]
    K --> L["enqueue_refresh"]
    L --> M["updater_loop"]
    M --> G
    N["CONNECTED 会话事件"] --> L
    P["EXPIRED 会话事件"] --> Q["RunSession 关闭旧句柄"]
    Q --> B
```

## 推荐源码阅读顺序

1. [KrpcProviderRuntime.cc](../../src/KrpcProviderRuntime.cc) 中的 `Run`。连接注册中心、启动业务线程，注册服务及实例，`WaitForRegistrations` 完成后输出服务已就绪。两个 ZooKeeper 配置均为空时仍可独立启用业务线程池。
2. [zookeeperutil.h](../../src/include/zookeeperutil.h) 与 [zookeeperutil.cc](../../src/zookeeperutil.cc)。`m_zhandle` 是 C 客户端句柄，读写锁保护句柄访问与销毁；会话状态、注册记录和条件变量由另外的互斥锁保护。`SessionWatcher` 记录状态，`RunSession` 在过期后关闭旧会话并重新初始化，`CheckSession` 连接成功后重放注册记录。
3. 读 `Publish`。`zoo_create` 返回 `ZNODEEXISTS` 时检查 `Stat.ephemeralOwner`。如果同名实例属于另一活跃会话，等待旧节点合法删除或过期，不抢占对方节点。
4. 读 `GetChildren`。`zoo_wget_children` 把读取和注册子节点 Watch 合在一次操作。如果父节点不存在，通过 `zoo_wexists` 监听其创建。随后读取每个子节点的数据。读取期间子节点刚好删除可以跳过，其他错误使本次查询整体失败。
5. [ZkServiceDiscovery.cc](../../src/ZkServiceDiscovery.cc)。`WatcherCallback` 只处理创建、删除和子节点变化并投递队列。`updater_loop` 逐个刷新；`refresh_all_watches` 在 CONNECTED 时安排全部已订阅服务重新读取并监听。`m_refresh_serial` 序列化首次订阅与刷新，重连全量刷新同样取得该锁，等待正在提交的首次订阅完成，避免遗漏服务。缓存读路径通过另一把短时互斥锁取得节点列表。
6. [registry_test.py](../../tests/registry_test.py) 与 [krpc_zk_test.cc](../../tests/krpc_zk_test.cc)。Python 启动真实 Java ZooKeeper 和 TCP 故障代理，C++ 进程使用 Protobuf Stub 做真实 RPC，并通过独立管理员会话观察临时节点所有者。

## 短断线与会话过期

```mermaid
sequenceDiagram
    participant P as Provider
    participant Z as ZooKeeper
    participant D as Discovery
    P->>Z: 会话 A 注册临时端点
    D->>Z: 读取列表并挂 Watch
    Z-->>D: 子节点变更通知
    D->>Z: 重新读取并重新挂 Watch
    Note over P,Z: 短断线后原会话恢复
    P->>Z: 确认本会话仍拥有实例
    Note over P,Z: 持续隔离直至会话 A 过期
    Z->>Z: 删除 A 的临时节点
    P->>Z: 新会话 B
    P->>Z: 重放临时节点注册
    D->>Z: 新会话或重连后重读与挂 Watch
```

短断线未超过会话期限时，临时节点仍属于原会话。会话真正过期时，服务端删除其临时节点，新建客户端句柄得到新会话并重新注册。ZooKeeper Watch 是一次性的变化通知，不等同于一个持续推送所有节点的消息流。收到通知后重新读取服务列表，连接恢复时再次核对已订阅服务。

## 实际试验

| 场景 | 实际观察 |
|---|---|
| 先订阅不存在的服务 | 持久父节点创建后自动发现实例 |
| 多次上下线 | 两个实例增加、正常退出及重新注册，列表反复刷新 |
| 短断线 | 断线期间第三个直接连接注册中心的实例加入。重连后列表更新，原两实例临时节点所有者不变 |
| ACL 导致子节点读取失败 | 旧节点列表保留。恢复读权限，不改变子节点列表，重试后发现新增端点 |
| 节点数据超长 | 拒绝截断数据并保留旧列表；恢复正确数据后自动重试 |
| 同名注册 | 另一活跃会话的节点仍归原所有者，删除原节点后新会话取得所有权 |
| 长断线 | ZooKeeper 日志观察到至少四个隔离会话过期，原两个端点消失。恢复网络后两个 Provider 使用新会话重新注册 |
| 恢复后变更 | 杀死一个实例、正常关闭其他实例、删除并重建父节点，Watcher 继续更新，Protobuf RPC 成功 |

在配置好 [依赖](../ZOOKEEPER_LICENSE.md) 的阶段工程执行。

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel 4
ctest --test-dir build/release -R '^krpc_registry$' -V
ctest --test-dir build/release -R '^krpc_registry$' --repeat until-fail:5 --output-on-failure
```

测试使用安装于本机的 ZooKeeper 3.9.1 Ubuntu 软件包，C API 链接 `zookeeper_mt`，Java 服务端由测试脚本启动。测试结束会关闭测试进程并清理临时数据。

最终版本完整工程 Debug、Release、ASan + UBSan 各通过 11/11，独立阶段各通过 9/9。阶段 Release 的完整注册发现用例连续通过 5 轮，总耗时 87.20 秒。该时间包含故障注入及进程启动，属于功能验证耗时。

## 学习知识与面试问答

- **临时节点和持久节点的区别？** 临时节点绑定创建会话，会话关闭或过期后被删除。持久父节点可由多个服务实例共享。
- **为什么不用 Watcher 直接同步查询？** ZooKeeper 客户端有专门的事件处理线程，在回调中执行阻塞 API 会延迟事件或形成依赖循环。通过队列投递给刷新线程。
- **服务发现失败为什么不更新成空列表？** 失败意味着不知道当前节点，成功返回空列表才表示本次读到了空服务列表。保留上次可用数据有助于容忍注册中心短时失联。
- **为什么不能删除同名节点来完成注册？** 活跃会话可能仍提供服务。检查 ephemeralOwner 并等待合法释放可避免另一个进程被错误移除。
- **练习** 阅读 `registry_test.py` 的两次代理关闭，先预测会话所有者是否变化，再对照试验。阅读 `ZkServiceDiscovery::updater_loop`，说明读失败后没有新的子节点事件为什么仍需重试。

## 当前边界

默认会话申请超时为 6000 ms，最终由 ZooKeeper 协商；初次连接与注册等待分别有限时。断线期间缓存仍可能包含失效端点，RPC 控制器报告网络错误。开放 ACL 适用于可信本机开发环境。端点数据按注册实例保持稳定，节点列表监听关注节点增删，未订阅每个子节点的任意数据修改。
