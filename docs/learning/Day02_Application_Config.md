# Day 02 应用初始化、配置与日志

日期为 2026-12-07。目标是从 `main(argc, argv)` 走通配置加载，能说明配置更新失败时旧值为何可用，以及为什么多个 Krpc 日志包装器必须协调同一个 glog 生命周期。

## 知识准备

- C++20。用 `std::string_view` 切分当行内容，写进哈希表时使用拥有内容的 `std::string`。掌握异常、临时对象、`swap`、互斥锁、`std::atexit` 和 RAII。
- Linux。理解 GNU `getopt` 的 `optarg`、`optind`、`opterr`，进程退出状态和标准错误。区分目录、缺失文件、文本格式错误等情况。
- 计算机网络。服务地址和端口由调用方读取配置，初始化模块保留原始字符串语义。先加载配置，再创建任何使用配置的服务或线程。套接字、地址解析和连接错误在随后对应阶段学习。

## 运行流程

```mermaid
flowchart TD
    A[程序入口传入 argc 和 argv] --> B[KrpcApplication::Init 解析 -i]
    B -->|参数有效| C[Krpcconfig::LoadConfigFile 按行读取]
    B -->|缺失或非法参数| E[标准错误输出并以非零值退出]
    C -->|读完且通过校验| D[交换临时配置与当前配置]
    C -->|读文件或语法失败| E
    D --> F[GetConfig 与 Load 提供键值]
    D -->|调用方创建日志包装器| G[KrpcLogger 管理 glog 生命周期]
```

### 1. 先读应用初始化

打开 `src/Krpcapplication.cc` 的 `Init`。原版用 `-i` 读取配置路径，本次保留入口与参数，增加缺失值、未知参数和多余位置参数的诊断。在项目使用的 GNU/Linux 环境中，`optind = 0` 可重新开始解析，测试在同一个进程内执行两次初始化。加载异常在入口转成可读的标准错误和失败退出码，独立调用配置类时可以自行处理异常。

再读 `GetInstance` 与 `deleteInstance`。互斥锁防止并发创建多个实例，退出清理只登记一次，释放时把指针交换为空，重复释放安全。调用 `deleteInstance` 前应结束实例的所有使用者。配置应在工作线程启动前完成初始化。

### 2. 再读配置类

打开 `src/Krpcconfig.cc` 的 `LoadConfigFile` 和 `Trim`。原版逐行读取并保存到哈希表。原先的固定行缓冲会截断长行，本次改为 `std::getline`，对每个字段裁掉首尾空白，兼容 Windows CRLF。

按第一个等号切分，值可含后续等号。保留重复键的第一条定义。空行和注释跳过，缺少等号或空键报告行号，诊断不回显条目内容。读入时只修改临时表，在完整读取后才用 `swap` 替换配置，这使重新加载成功时删除旧键，重新加载失败时保留上一次完整配置。保留原版 `Load` 对缺失键返回空串的行为。

### 3. 最后读日志包装

打开 `src/include/KrpcLogger.h` 的构造、析构和静态日志方法。原版用 RAII 初始化和关闭 glog，本次增加受互斥锁保护的活动实例计数。第一个包装器在需要时初始化 glog，最后一个包装器只关闭它们自己创建的 glog。如果上层已初始化 glog，最终清理由上层负责。日志调用仍使用原版方法名和 glog。管理包装器生命周期的代码应先停止产生日志的线程，再释放最后一个包装器。

## 实际验证与源码来源

源码基于已核验的 Krpc 归档。阶段内的应用、配置及日志源文件均对应真实功能修改。未调整 RPC 网络层。阶段 Debug、Release 和 ASan/UBSan 各通过 CTest 2/2。新增 `krpc_startup` 实际运行测试进程，覆盖 CRLF、长行、无末尾换行、重复键、坏配置后数据保留、错误命令行、单例并发和 glog 所有权。

```bash
cmake -S . -B build/debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug
ctest --test-dir build/debug -R krpc_startup --output-on-failure
```

## 面试问答与练习

- **为什么先写临时哈希表？** 任何异常都发生在替换之前，调用者仍能使用上一次完整配置。成功时只对容器做一次交换。
- **为什么不能把每个 `KrpcLogger` 都当作独立的 glog 生命周期？** glog 初始化状态由进程共享。任一实例提前关闭都会影响其他使用者。
- **为什么配置错误分两层处理？** 待重用的配置类用异常表达失败，程序入口负责决定如何诊断和退出。
- **推荐顺序。** `KrpcApplication::Init` → `Krpcconfig::LoadConfigFile` → `Trim` 和 `Load` → `KrpcLogger` → `tests/startup_test.py` → `tests/krpc_startup_test.cc`。
- **动手练习。** 给测试配置加一条含两个等号的值、一条重复键和一条空键，观察哪几次读取成功，再用一个有效配置确认失败的重载仍保留旧值。
