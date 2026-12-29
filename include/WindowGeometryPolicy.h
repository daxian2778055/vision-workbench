#pragma once

#include <QPoint>
#include <QRect>
#include <QSize>

/// 窗口收进屏幕可用区的纯几何计算（OP-061）：把 clampToAvailableScreen 的
/// 夹持逻辑从 QWidget 抽出来，按可用区/窗口边框/内容尺寸即可单测。
struct WindowClampResult {
    QSize size;               ///< 目标内容区尺寸
    QPoint position;          ///< 目标窗口左上角（frame 坐标）
    bool sizeChanged = false;
    bool positionChanged = false;
};

/// 计算把内容区 contentSize、当前窗口 frame 收进 available 后的尺寸与位置。
/// 先按可用区减边框限制内容区（下限 640×480），再按新边框尺寸把窗口夹回可用区；
/// 可用区或内容尺寸为空时原样返回。
WindowClampResult clampWindowToAvailable(const QRect &available, const QRect &frame,
                                         const QSize &contentSize);
