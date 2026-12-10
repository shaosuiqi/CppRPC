# Day 04 Protobuf 与 Krpc 分帧

日期为 2026-12-10。学习目标是能从 TCP 字节流找到一帧的边界，分清固定宽度的网络长度字段和 Protobuf 的字段编码，读懂完整工程如何在收到一帧后把业务字节交给服务端处理。

## 线格式

请求由四段组成。

```text
[总长 4B][协议头长 4B][RpcHeader][业务 Payload]
```

总长包含协议头长字段、Protobuf 头、业务体，共同受 16 MiB 上限约束。前置总长字段本身占另 4 字节。两个固定长度字段用 `htonl` 和 `ntohl` 转换字节序。响应单独采用 `[响应体长度 4B][Protobuf 响应体]`，零长度响应体有效。

`src/Krpcheader.proto` 延续归档原版字段。编号 1 和 2 是服务名与方法名的 `bytes`，编号 3 是业务体长度 `uint32`。生成的传输头使用 `LITE_RUNTIME`，因为这层只读写已知字段。独立协议库可链接 Protobuf Lite，完整工程的业务消息和服务描述符仍使用完整运行库。 [Protobuf C++ 生成说明](https://protobuf.dev/reference/cpp/cpp-generated/#messages)

## 源码阅读顺序

1. **编码请求。** `encode_request_header` 检查名称和业务长度，生成 Protobuf 头，再计算两个固定长度字段。完整工程在 `Krpcchannel.cc` 保留四段 iovec，业务体保持在现有缓冲区。
2. **解码请求。** `decode_request` 先读总长，再读协议头长。两层长度可以互相校验时立即检查。输入还不足时返回 `incomplete`，不会推进缓冲区。完整帧才解析 Protobuf，并要求服务名、方法名和 `args_size` 一致。
3. **处理连续帧。** 完整帧给出 `consumed`，调用方按这个值推进。紧随其后的下一帧仍留在输入缓冲区。业务体是 `std::string_view`，服务端先拷贝给工作线程，再调用 `retrieve`。
4. **读写响应。** `encode_response` 为 4 字节长度留位置，调用 `AppendToString` 追加 Protobuf 响应，再回填长度。客户端在分配接收缓冲区前用 `decode_response_size` 校验响应上限。

```mermaid
flowchart TD
    A[TCP 缓冲区] --> B[检查总长和协议头长]
    B -->|非法| E[返回 invalid]
    B -->|数据不足| F[保留缓冲并等待]
    B -->|完整帧| C[解析 RpcHeader 并校验业务体长度]
    C -->|有效| D[返回一帧及 consumed]
    C -->|非法| E
    D --> H[推进当前帧后可继续读取下一帧]
```

## 验证与练习

独立阶段 Debug、Release 和 ASan/UBSan 各通过 CTest 4/4。完整工程的 Debug 和 Release 各通过 6/6。

`tests/krpc_protocol_test.cc` 用固定字节序列校验原请求和响应，逐个尝试合法帧的所有不完整前缀，再验证连续帧、空业务体、长度不符和上限。完整工程的回环测试还检查头长矛盾时无需等待整个报文，以及业务长度不符时连接被关闭。

可练习手算测试中的 `S`、`M` 和两字节业务体是如何得到请求总长 14 的。再把第一个完整帧和第二个半帧放在同一缓冲区，观察推进前后的解码结果。以下命令可单独重跑协议测试。

```bash
ctest --test-dir build/release -R '^krpc_protocol$' --output-on-failure
```

## 面试问答

- **为什么不能按一次 `recv` 确定一条消息？** TCP 提供连续字节，分段和合并由接收时机决定。应用协议用长度重建消息边界。
- **为什么内层协议还要存 `args_size`？** 它是原版头字段。用外层长度计算出的剩余字节与之比较，可以在交付业务体前验证一致性。
- **为什么不能把业务体的 `string_view` 直接交给工作线程？** 它借用原接收缓冲区。缓冲区推进或扩容后，后台任务需要自己拥有数据。
