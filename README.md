# CppRPC

CppRPC 是基于 Krpc 的 C++20 RPC 学习与二次开发项目。Day 01 阶段发布包含 CMake 基础工程、工具链验证、原版许可证和中文学习记录。RPC 模块将在完成对应验证后随各阶段公开。

Krpc 原版来源为维护者提供的 `Krpc-main(1).zip`，SHA-256 为 `c0f0231be1abda3ec869f8c164cfe4e018d56a74552d4bc7a2a02a9ded61d6c6`。原始 GPL-3.0 许可证随本仓库保留。 [许可证](LICENSE) · [阶段范围](docs/STAGE.md)

在 Ubuntu 24.04 中使用支持 C++20 的编译器、标准库和 CMake 3.20 以上版本。

```bash
cmake -S . -B build/day01 -DCMAKE_BUILD_TYPE=Release
cmake --build build/day01
ctest --test-dir build/day01 --output-on-failure
```

该测试验证本阶段的工具链和 Krpc 路由所需的 C++20 标准库接口。 [Day 01 学习记录](docs/learning/Day01_Project_Setup.md)
