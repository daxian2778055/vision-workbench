#pragma once

#include "HalconWindow.h"   // OverlayShape
#include "ImageFrame.h"

#include <QFont>
#include <QImage>
#include <QPainter>
#include <QRectF>
#include <QSize>
#include <QVector>

/// 结果叠加图元绘制（WS-17）：HalconWindow 的界面绘制与「输出图像」渲染图保存共用同一份实现，
/// 保证存到硬盘的渲染图与界面看到的叠加内容一致（同一套图元、颜色、线宽、字号、透明度、锚点）。
namespace OverlayRenderer {

/// 把 shapes 画到 painter 上：imageRect 是图像在 painter 坐标里的矩形，imageSize 是源图像像素尺寸。
/// 图元坐标按 imageRect / imageSize 等比映射（界面缩放与 1:1 原图渲染走同一段代码）。
void drawShapes(QPainter &painter, const QVector<OverlayShape> &shapes,
                const QRectF &imageRect, const QSize &imageSize, const QFont &baseFont);

/// 按原图尺寸把叠加图元画到图像上（图像像素 1:1，图元坐标即图像坐标），返回 3 通道 BGR 渲染帧；
/// 帧信息沿用输入帧。输入无效或转换失败返回空帧（不静默回退原图）。
ImageFrame renderFrame(const ImageFrame &image, const QVector<OverlayShape> &shapes);

}   // namespace OverlayRenderer
