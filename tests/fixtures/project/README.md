# 工程事务夹具 v1

用途：OP-005 的工程夹具，为 M1 的事务式加载/切换（OP-012）提供离线预期。消费方是 `ReliabilityRegressionTest::projectLoadTransactionFixture`，输入为 [transaction-v1.json](transaction-v1.json)。

## 独立期望的来源

- 先加载一份合法的最小工程（一个空流程），这次加载必须成功。
- 再分别加载两份坏工程：JSON 截断、无流程。两者都必须返回失败。
- 失败后调用方的场景列表不被写入；工程管理器的 lastFilePath、只读旗、完整性注记必须保持加载前的值；ProjectPaths 的方案锚也必须回灌到原值。
- 失败后再加载合法工程仍应成功，证明失败没有留下“半切换”现场。
- 追加的 [schema-compat-v1.json](schema-compat-v1.json) 冻结 schema 兼容边界：显式 v1 与缺省版本按 v1 加载，保存投影为当前 v2；未来、非整数和非数值版本拒绝，且不更改已装载工程、全局快照或输入文件。
- 载入成功但主窗口后续中止切换时，载入元数据快照须一起恢复 `lastLoadedRoot`、只读/注记/拒载状态与独立方案锚；全局状态仅在旧执行器停稳后提交，超时分支不得重放全局配置。
- `ProjectPathsTest::testCommitGlobalsFailureRollsBack` 通过不支持的通信设备类型触发延迟全局提交失败，验证所有全局配置快照恢复到提交前状态。
- `ProjectPathsTest::testRuntimeLayoutFailuresAbortCommit` 分别注入布局快照不可读与原子写入目标被占用为目录，确认不半提交并验证全局配置回滚。

## 验证范围

只验证本地明文 JSON 路径、元数据快照纪律与模拟通信配置加载失败时的整组回滚。不覆盖加密信封、外部路径确认、真实设备/驱动提交、崩溃恢复与真实磁盘故障；这些属于后续任务。测试在临时目录运行，不覆盖用户工程。

版本与本轮证据在 [执行清单](../../../docs/优化执行清单.md) 维护。
