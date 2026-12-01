# BytePack 旧布局夹具 v1

用途：OP-005 的第一片，为 ADR-006/OP-010 提供旧行为证据。输入为 [legacy-layout-v1.json](legacy-layout-v1.json)，由 ReliabilityRegressionTest 的 bytePackLegacyLayoutFixtures 与 bytePackEditorCancelPreservesLayout 消费。

这些是**旧布局特征测试**，不是推荐用户将宽数值截成短字段。改变规则时必须显式区分旧配置与新配置，并保留旧夹具或迁移验证，不能直接改期望使测试变绿。

## 独立期望的来源

所有 expectedHex 手工按字节填写，不调用 packData、QDataStream 或另一个生产编码器生成：

- uint32 305419896 = 0x12345678，小端自然字节 `78 56 34 12`；长度1/3分别截为 `78` / `78 56 34`。
- int16 -2 的16位补码为0xfffe，小端 `fe ff`；旧扩宽规则是尾部补0，不是符号扩展，所以长度4为 `fe ff 00 00`。
- float 1.5 的 IEEE754 binary32 为0x3fc00000，小端 `00 00 c0 3f`；长度2截为两个0，长度6补两个0。
- 绝对偏移3的单字节0xb7之前填三个0。
- 重叠样例先在偏移2写 `78 56 34 12`，再在偏移3写0xaa；最终 `00 00 78 aa 34 12`。调换写入顺序则后写uint32恢复0x56。两者均在报文高水位6后追加动态0xbb，不采用被忽略的顺序字段 offset=999。
- 前缀覆盖样例在 `78 56 34 12` 的开头写0xff，保留尾部，再追加uint16 39612 = 0x9abc，因此 `ff 56 34 12 bc 9a`。
- 旧 JSON 有 offset 无模式标志时按绝对定位；无 offset 时顺序追加。分别以0x1234/0x5678和偏移2/6核对。

## 验证范围

12组输入，每组执行两条测试路径，共24个 QtTest 数据行：

1. 从固定 JSON 加载，对照独立字节；编辑确认后配置与字节不变；连续三次真实 JSON 文本序列化/解析后仍相同。
2. 在真实 Qt 编辑控件中更改启用状态、流程绑定、偏移、长度、值、变量键、类型、模式，添加/删除行后点击取消；对话框存活及销毁后，原事件完整 JSON 与字节均不变。

每条 fixture 是发送事件的 fields 输入，不是完整 `.vfp` 工程。动态字段只取本地 QVariantMap；测试不调用发送接口，不控制真实设备。错误数值、累计上限、缺键和本地 UDP 自动上报沿用现有独立测试，本夹具不重复替代它们。

测试数据加载器校验版本、12组数量、非空且不重复的ID、非空字段和规范十六进制；缺失/损坏数据会使测试失败。运行时需要源码中的该 JSON；使用 QFINDTESTDATA 定位，不依赖进程 cwd。

## 运行

在仓库根执行 `cmake --build build --config Release --target reliability_regression_test --parallel 4`，然后 `ctest --test-dir build -C Release -R "^ReliabilityRegressionTest$" --output-on-failure`。完整回归仍使用 tools/ci.ps1，不以这条单项命令替代。

版本与本轮哈希、测试结果在 [执行清单](../../../docs/优化执行清单.md) 维护。尚未定案的新配置校验、畸形 JSON 拒绝策略及真机协议验证不属于本夹具通过范围。
