# OP-053 DNN/OCR/模型/训练接口与资源缓存盘点（切片 1）

> 由源码关键词静态盘点。只列出组件与缺口，不改推理、训练或缓存行为。

## 摘要

- 涉及文件：**73** 个，关键词命中 **952** 次（Dnn/OCR/Onnx/Model/Training/Cache/Yolo/Anomaly）。
- 主要组件：DNN 推理节点（Detect/Segment/Infer/Anomaly）、OCR（DeepOcr/Ocr）、DnnNetCache、训练与标注对话框（TrainingRunner/TrainingWizard/YoloAnnotation）、模板配置。

## 关键词最多的文件

| 文件 | 命中 |
|---|---:|
| src\TrainingRunnerDialog.cpp | 133 |
| src\FlowExecutor.cpp | 108 |
| src\DnnDetectNode.cpp | 39 |
| src\NodeRegistry.cpp | 39 |
| src\OpencvTemplateMatchNode.cpp | 38 |
| src\AnomalyDetectNode.cpp | 36 |
| src\DnnNetCache.cpp | 33 |
| src\DeepOcrNode.cpp | 32 |
| src\DnnSegmentNode.cpp | 29 |
| src\DnnInferNode.cpp | 27 |
| src\ObjectCountingNode.cpp | 24 |
| src\OcrNode.cpp | 23 |
| src\TrainingWizardDialog.cpp | 23 |
| src\TemplateConfigDialog.cpp | 21 |
| include\FlowExecutor.h | 20 |

## 本切片未做（OP-053 其余部分）

- 模型格式与加载路径、缓存键/淘汰策略、并发加载（single-flight）与内存上限。
- 训练产物路径、标注数据格式与训练接口契约。
- 多流程共享同一模型/缓存的隔离（与 OP-031 重叠）。
- 真实模型上的精度/性能验证。
