#pragma once

#include "HalconNode.h"

/// \u5FAA\u73AF\u7B97\u5B50\uFF1A\u8BBE\u7F6E loopCount \u540E\uFF0C\u6267\u884C\u5668\u5C06\u91CD\u590D\u6267\u884C\u4E0B\u6E38\u5FAA\u73AF\u4F53
class LoopNode : public HalconNode
{
    Q_OBJECT
public:
    explicit LoopNode(QObject *parent = nullptr);

    /// 继承来的“输入图像”端口只是 HalconNode::init() 的副产品：循环节点是控制结构，
    /// 图像仅作可选透传，空载应透传空并判成功（E5）⇒ 不能被空图像守卫按“必须有图”处理。
    bool requiresInputImage() const override { return false; }
    void init() override;
    void run(bool autoSwitch = true) override;
    QWidget *createParamPanel() override;
};
