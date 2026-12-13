---
name: visionflow-controlled-regression
description: Run VisionFlow controlled regression with red-arm proof, CTest, gates, log hashes and ledger handoff. Use for OP tasks, defect verification or handoff. Do not use for code explanation or device certification.
---

# VisionFlow 受控回归与台账交接

本技能只适用于 `e:\halcon\2\xin1` 的 C++17 / Qt 6 工程。目标是用可复核证据推进一小片任务，不把测试数量、方案描述或历史通过冒充完成。

## 开工边界

1. 先读 `AGENTS.md`、`docs/优化总计划.md`、`docs/优化执行清单.md`，按任务需要读 `docs/对标与验收矩阵.md` 和专项盘点。
2. 核对 `HEAD`、`git status --short`、用户最新指令与当前 `EXEC` 记录。既有未提交改动属于用户或前序工作，不覆盖、不回滚、不混入无关提交。
3. 用户说“继续”时，推进最早可执行的高优先级缺口；先核实旧台账是否已被后续提交覆盖。若实现已存在，不重复修改，改为补独立回归或校正过期状态。
4. 每轮只选一个可验证切片。不新增通信协议、不放开运行中拓扑编辑、不接真实设备或外部写入，除非用户明确授权。
5. 不自动提交、推送、上传、支付或停止真实 PLC。

## 假设与红臂

1. 把“疑似缺陷”写成可观察条件：节点执行顺序、输出值、失败计数、数据库记录、信号次数或状态。
2. 夹具必须能区分对错。先固定身份、轮次、执行次数、输入和保存顺序；不要把新 run 的 roundId 当成上一轮序号，也不要用 `roundFinished` 推断当前第几轮，因为该信号在结果交付后才发射。
3. 红臂只改变待验证的那一条生产逻辑，并同步相关基线，避免多处新旧口径混搭造成假红。记录失败用例、实际值、期望值、通过/失败总数和日志。
4. 若红臂因夹具错误、其他既有测试或混合算法失败，该次红臂无效；修正后重跑，不得作为因果证据。
5. 临时破坏点使用唯一标记，例如 `TEMP_RED`。取得结果后立即恢复，并搜索标记、复核差异。红臂日志与最终通过日志分开保存。
6. 不为变绿删除测试、放宽阈值、跳过门禁或改写独立真值。若旧期望错误，必须给出行为规范或独立证据。

## Windows 构建与测试

在 PowerShell 中使用 `;` 或显式 `if ($LASTEXITCODE -ne 0)`，不要使用 bash/cmd 的 `&&`。

```powershell
cmake --build build --config Release --target <target> --parallel 4
ctest --test-dir build -C Release -R '^<TestSuite>$' --output-on-failure --timeout 180
```

- 测试必须经 `ctest` 启动；直接运行测试 exe 可能因缺少 Qt/DLL 搜索路径返回 `0xC0000135`。
- 定向通过后执行最终全量构建与完整 CTest：

```powershell
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure --timeout 180
```

- 若最终只改了测试源码，也要重编并重跑受影响目标；台账哈希必须对应最终交付树，而不是红臂前或中间版本。
- 对顺序、并发或生命周期敏感的新用例，用 `--repeat until-fail:3` 或更高次数检查稳定性。
- 区分“本轮通过、历史通过、已登记未验证、真机通过”。未运行性能、soak、TSAN、真实设备或协议 ACK，就明确写未覆盖。

## EOL 与静态门禁

```powershell
python tools/eol_shape_gate.py
python tools/log_citation_gate.py
python tools/ledger_size_gate.py
python tools/register_shape_gate.py
powershell -NoProfile -ExecutionPolicy Bypass -File tools/doc_check.ps1
git diff --check
```

- 当前 EOL 基线是 `tracked=823 tool_written=255 offenders=0`；`tests/production_frame_queue_test.cpp` 和 `ui/MainWindow.ui` 等 LF 计数文件不得无意改成 CRLF。
- 多行 Edit 因 CRLF 失配时，改用小范围单行锚点，不要整文件重写。
- `log_citation_gate.py` 若因既有 HOSTRC 文件缺失为 RED，逐项确认是否为基线中的历史缺失。不得重建空日志、删除基线或放宽门禁；新增台账引用的本机日志必须真实存在。
- `ledger_size_gate.py` 的容量口径是 `docs/对标差距推进计划.md` 与登记附表，不是 `docs/优化执行清单.md`。历史 EXEC 记录只追加，不改写旧结论；当前任务行和“当前执行入口”可以更新为最新证据。

## 证据与台账

日志写入 `build/` 下的独立文件，不提交 build 日志、测试数据库、临时目录或失败索引。

```powershell
Get-FileHash build/<final-build>.log,build/<final-ctest>.log,build/<red-arm>.log -Algorithm SHA256
```

每个 EXEC 追加简短记录：

- 基点 HEAD、dirty 来源、是否提交/推送、是否接触真实设备。
- 实际改动的文件、接口和失败路径；若只有测试或文档净改动，明确写出。
- 红臂是否有效、失败读数和恢复情况；无效红臂也要说明，不能包装成证据。
- 最终命令、退出码、CTest 总数/失败数/耗时、关键单测 totals、日志路径与 SHA256。
- 静态门禁读数，以及未验证项和下一项。

最后用 `git status --short`、`git diff --name-only` 和 `git diff --check` 复核。只汇报实际完成内容、剩余风险和下一项；未经用户明确要求不提交或推送。若用户随后要求提交，只暂存本轮明确文件，禁止 `git add .`。
