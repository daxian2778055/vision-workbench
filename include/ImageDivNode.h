#pragma once

#include "HalconNode.h"

/// 图像除法算子（图像 ÷ 图像 / 常数）
class ImageDivNode : public HalconNode
{
    Q_OBJECT
public:
    explicit ImageDivNode(QObject *parent = nullptr);
    void init() override;
    void run(bool autoSwitch = true) override;
private:
    cv::Mat m_workCopy;   ///< WS-20：第二输入图就地改像素前的复用缓冲（不发布）
};
