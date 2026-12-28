#pragma once

#include "HalconNode.h"

/// 图像减法算子（图像 - 图像 / 常数）
class ImageSubNode : public HalconNode
{
    Q_OBJECT
public:
    explicit ImageSubNode(QObject *parent = nullptr);
    void init() override;
    void run(bool autoSwitch = true) override;
private:
    cv::Mat m_workCopy;   ///< WS-20：第二输入图就地改像素前的复用缓冲（不发布）
};
