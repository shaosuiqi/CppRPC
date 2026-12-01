# Day 01 基础工程与构建

## 目标和知识准备

能从干净的目录配置、编译并运行 CTest，能解释阶段发布与完整本地验证的版本边界。C++ 部分检查语言标准、标准库特化、`shared_ptr<const T>` 和 acquire/release。Linux 部分练习用 WSL 打开工程、查看 G++ 版本、辨别源码目录与构建目录，以及理解可执行程序的退出状态。网络部分建立边界意识，TCP 连接、消息序列化和服务发现依赖之后发布的模块，Day 01 的测试只验证它们将依赖的工具链。

## 源码及流程

```mermaid
flowchart LR
    A[CMakeLists.txt] --> B[配置 C++20 与 CTest]
    B --> C[编译工具链测试]
    C --> D[CTest 运行]
    D --> E[检查待发布文件]
```

1. 根 `CMakeLists.txt` 第 1–6 行定义工程、要求 C++20 并关闭编译器方言扩展。第 8–12 行调用 CTest，在 `BUILD_TESTING` 开启时构建并注册测试。
2. `tests/toolchain_smoke.cc` 的 `main` 创建不可变的共享值。release store 发布已经构造的对象，acquire load 取得该对象。测试核对指针和数据，失败通过进程退出码报告。
3. `README.md` 提供可复跑的命令。 `LICENSE` 保留 Krpc 归档的 GPL-3.0 文本。

## 原版能力、问题与适配

原版 Krpc 已提供 C++20 RPC 和原子路由快照。阶段仓库起点的旧 README 描述的是 C++17，无法说明当前 Krpc 来源及可构建范围。本阶段更新说明和许可证，增加独立 CMake 目标以及标准库冒烟测试。正式 RPC 的代码与第三方依赖随后按需加入。

## 验证

在 WSL Ubuntu 24.04 使用 G++ 13.3.0 与 CMake 3.28.3 执行 README 命令。Debug 和 Release 均已通过 CTest 的 `cpp20_toolchain_smoke`。使用 `cmake -S . -B build/day01-debug -DCMAKE_BUILD_TYPE=Debug` 可以复跑 Debug。

## 面试问答与练习

- 如何保证编译成 C++20？CMake 同时设置标准版本与 `CMAKE_CXX_STANDARD_REQUIRED`。
- 原子 `shared_ptr` 是否一定无锁？标准保证其原子语义，具体实现可能使用锁。
- CTest 如何区分成功与失败？约定测试程序返回零表示成功，非零表示失败。
- 建议按 CMake、工具链测试、README、许可证的顺序阅读。亲手编译 Debug 和 Release，再把测试的期望值改错一次，观察 CTest 如何报告失败，最后恢复改动。
