#pragma once

#include "HalconNode.h"

/// OpenCV 角度测量：两条线段（端点给定）的夹角，替代替换版环境下被禁用的 HALCON AngleMeasureNode。
/// 纯几何计算（无 HALCON 区域链路依赖），可无图运行，头测友好。
class OpencvAngleNode : public HalconNode
{
    Q_OBJECT
public:
    explicit OpencvAngleNode(QObject *parent = nullptr);

    void init() override;
    bool process() override;
    void run(bool autoSwitch = true) override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    /// VM「模块结果」展示口径：夹角/线长/线角/交点/平行
    QVector<NodeResultField> resultDisplayFields() const override;

private:
    /// 每轮执行前作废上一轮几何读数；失败/早退轮保持有限零值，避免面板展示旧夹角
    void clearReadings();
};
