#pragma once

#include "HalconNode.h"

/// N 点标定算子（像素坐标 → 世界坐标仿射变换）
class NPointCalibNode : public HalconNode
{
    Q_OBJECT
public:
    explicit NPointCalibNode(QObject *parent = nullptr);
    void init() override;
    bool process() override;
    void run(bool autoSwitch = true) override;

private:
    /// 每轮失败时清空精度/变换读数（原因键 calibNote 由 run 按失败分支写）
    void clearReadings();
};
