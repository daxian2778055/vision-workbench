# W1-v1 离线确定性回放输入

关联 OP-003/005。这是自造的微型功能夹具，不是现场图像、不用于性能或算法准确率结论。完整工作负载与外部输入缺口见[工作负载卡](../../../docs/M0工作负载与输入卡.md)。

## 固定输入与独立真值

[project.vfp](project.vfp) 是当前 schemaVersion=2 可加载的裸 JSON 工程；[contract.json](contract.json) 保存预期值与发送字段；[sha256.json](sha256.json) 冻结这两份文件及三张图像的原始字节摘要。裸JSON属于已有兼容入口，不是交付包或完整性签名。

图像是无压缩文本 PGM（P2），16×12、单通道8位，背景0、前景255。无随机数、模型或用户数据。坐标按(x,y)、左上原点、零起算；矩形端点包含在内：

| 输入 | 前景矩形 | 手算面积 | Blob数 | 分类 | 小端报文 |
|---|---|---:|---:|---|---|
| input-ok.pgm | x=4..7，y=3..5 | 4×3=12 | 1 | OK | 0c 00 01 00 |
| input-ng.pgm | x=4..6，y=3..4 | 3×2=6 | 1 | NG | 06 00 01 00 |
| input-empty.pgm | 无 | 0 | 0 | NG | 00 00 00 00 |

期望由矩形像素计数与uint16小端规则手工给出，不从节点输出或编码器生成。分类条件为前景像素数处于闭区间[10,14]。本样本至多一个Blob，因此前景像素数与最大Blob面积相等；多Blob情况下不应视为相同量。

## 当前工程接线

模块1=MVS图像源，显式sourceType=0（LOCAL_FILE），不打开相机；模块2=硬阈值二值化[128,255]；模块3=Blob不再二值化、面积筛选[1,192]；模块4=数据分类。

接线为1→2，2→3，2→4。遵守当前单聚合输出，均使用可见端口0。分类读取二值化输出的主数值（前景像素数），不是把Blob的主值“数量”错当“面积”。Blob显式okWhenNumIsZero=true，仅表示测量成功；工件NG由分类字符串表示，不能将round.passed解释为工件OK。

报文为偏移0的uint16 `3.maxBlobArea` 与偏移2的uint16 `3.blobCount`，长度均2；只在测试内对轮末不可变payload调用packData。没有发送设备、socket、PLC、存图或业务记录节点，也不提交全局设备配置。

## 验证入口与边界

ReliabilityRegressionTest::offlineW1Workload校验五份输入摘要，将工程和图像复制到临时目录，走真实loadProject和FlowExecutor，分别运行OK→NG→空白；核对类型/模块号/连线、像素数、面积/数量、分类、本轮序号与字节。再走saveProject→loadProject，将同样三张输入运行一遍，合计六轮。

单项运行（先构建）：`build/bin/Release/reliability_regression_test.exe offlineW1Workload`。需要与既有QtTest环境一致的dist/OpenCV DLL与Qt插件路径；常规验证使用tools/ci.ps1，不以单项命令替代全套回归。

当前仍使用QApplication/FlowScene，不是新核无GUI回放。未覆盖真实接收、业务DB记录、缺图/字段异常/中途停止、屏幕ROI及现场测量精度；这些继续属于OP-005/M2及后续任务。临时测试DB初始化不等于业务结果持久化验证。

更改输入或预期需说明合同变更理由，审查后同步版本与摘要；不能仅为消除测试失败改真值。同目录.gitattributes仅为这些夹具固定LF换行，避免Windows检出时改变原始字节摘要；不改变仓库其他文件的换行策略。
