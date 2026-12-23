#pragma once

#include "HalconNode.h"

/// DeepOCR 节点：经按需加载的可选 HALCON 插件识别图像文字（非 OCR 路径不触碰 HALCON）。
class DeepOcrNode : public HalconNode
{
    Q_OBJECT
public:
    explicit DeepOcrNode(QObject *parent = nullptr);

    void init() override;
    void run(bool autoSwitch = true) override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    /// VM「模块结果」展示口径：识别文本/单词数/置信度
    QVector<NodeResultField> resultDisplayFields() const override;
};
