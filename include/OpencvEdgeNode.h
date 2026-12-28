#pragma once

#include "HalconNode.h"

/// OpenCV 边缘检测节点（Canny）：替代替换版环境下损坏的 HALCON 边缘/区域链路
class OpencvEdgeNode : public HalconNode
{
    Q_OBJECT
public:
    explicit OpencvEdgeNode(QObject *parent = nullptr);

    void init() override;
    void run(bool autoSwitch = true) override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    /// VM「模块结果」展示口径：边缘像素数
    QVector<NodeResultField> resultDisplayFields() const override;

private:
    cv::Mat m_smoothed;   ///< WS-20：高斯平滑复用缓冲（不发布，避免就地写回输入视图）
};
