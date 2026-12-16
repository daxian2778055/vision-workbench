#pragma once

#include "NodeBase.h"

#include <QColor>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPointF>
#include <QPolygonF>
#include <QtMath>

/// 流程画布视觉与连线几何的唯一口径（对标 VisionMaster 4.4 深色工作台）：
/// - 节点卡片配色/尺寸常量：节点图元、拖拽幽灵、落点预览、鹰眼共用；
/// - 连线三次贝塞尔几何：真实连线、拖拽预览、落点自动连线预览、单元测试共用。
namespace FlowCanvasStyle {

// ---- 画布与卡片 ----
inline constexpr qreal kCornerRadius = 8.0;
inline constexpr qreal kAccentBarWidth = 4.0;
inline constexpr qreal kCardMargin = 8.0;        ///< 拖拽幽灵四周透明边距（热点对齐）
inline constexpr qreal kNodeWidth = 120.0;
inline constexpr qreal kNodeHeight = 80.0;

inline QColor canvasBackground() { return QColor(0x46, 0x47, 0x4a); }
inline QColor cardFill() { return QColor(0x42, 0x44, 0x48); }
inline QColor cardHoverFill() { return QColor(0x48, 0x4a, 0x4f); }
inline QColor cardBorder() { return QColor(0x64, 0x68, 0x71); }
inline QColor cardHoverBorder() { return QColor(0x8b, 0x92, 0x9d); }
inline QColor selectedColor() { return QColor(0x3e, 0xa0, 0xff); }
inline QColor titleColor() { return QColor(0xf0, 0xf3, 0xf7); }
inline QColor titleDisabledColor() { return QColor(0x9a, 0xa0, 0xa9); }
inline QColor secondaryTextColor() { return QColor(0xb8, 0xbd, 0xc7); }
inline QColor badgeBackground() { return QColor(0, 0, 0, 60); }
inline QColor okColor() { return QColor(0x73, 0xd1, 0x3d); }
inline QColor ngColor() { return QColor(0xff, 0x78, 0x7f); }
inline QColor abortedColor() { return QColor(0xe8, 0xb3, 0x3d); }
inline QColor idleColor() { return QColor(0x9a, 0xa0, 0xa9); }
inline QColor disabledColor() { return QColor(0x6f, 0x74, 0x7c); }

/// 按算子分类取强调色（复用工具箱分类色，避免画布/工具库两套颜色）。
inline QColor accentColor(int nodeType)
{
    switch (nodeType) {
    case NodeBase::IMAGE_ACQUISITION: return QColor(0x18, 0x90, 0xff);
    case NodeBase::IMAGE_PROCESSING:  return QColor(0x52, 0xc4, 0x1a);
    case NodeBase::SHAPE_ANALYSIS:    return QColor(0xfa, 0xad, 0x14);
    case NodeBase::MEASUREMENT:       return QColor(0xff, 0x4d, 0x4f);
    case NodeBase::LOGIC:             return QColor(0x72, 0x2e, 0xd1);
    case NodeBase::OUTPUT:            return QColor(0xff, 0x76, 0x32);
    default:                          return QColor(0x18, 0x90, 0xff);
    }
}

// ---- 连线 ----
inline constexpr qreal kArrowSize = 9.0;
inline constexpr qreal kEdgeHitWidth = 14.0;
inline QColor edgeColor() { return QColor(0x4a, 0xc4, 0xff); }
inline QColor edgeHoverColor() { return QColor(0x86, 0xd4, 0xff); }
inline QColor edgeSelectedColor() { return QColor(0xff, 0xd8, 0x66); }
inline QColor edgeValidColor() { return QColor(0x52, 0xc4, 0x1a); }
inline QColor edgeInvalidColor() { return QColor(0xff, 0x4d, 0x4f); }

struct EdgeGeometry {
    QPointF start;
    QPointF control1;
    QPointF control2;
    QPointF end;
    QPainterPath path;
};

/// 三次贝塞尔连线：两端保持水平切线，形成节点图常见的 S 形平滑曲线。
/// 反向（目标在源左侧）时增大控制点偏移，避免曲线紧贴节点；dx≈0 的竖直连接同样有平滑过渡。
inline EdgeGeometry edgeGeometry(const QPointF &source, const QPointF &target)
{
    EdgeGeometry g;
    g.start = source;
    g.end = target;
    const qreal dx = target.x() - source.x();
    qreal ctrl = qMax(56.0, qAbs(dx) * 0.5);
    if (dx < 0.0)
        ctrl = qMax(ctrl, 76.0 + qAbs(dx) * 0.35);
    g.control1 = QPointF(source.x() + ctrl, source.y());
    g.control2 = QPointF(target.x() - ctrl, target.y());
    g.path.moveTo(g.start);
    g.path.cubicTo(g.control1, g.control2, g.end);
    return g;
}

/// 按真实末端切线（control2 → end）构造箭头三角形。
inline QPolygonF arrowPolygon(const QPointF &tip, const QPointF &from, qreal size = kArrowSize)
{
    const QPointF delta = tip - from;
    const qreal len = std::hypot(delta.x(), delta.y());
    if (len < 1e-6 || size <= 0.0)
        return QPolygonF();
    const QPointF dir(delta.x() / len, delta.y() / len);
    const QPointF perp(-dir.y(), dir.x());
    const QPointF base = tip - dir * size;
    const qreal half = size * 0.52;
    return QPolygonF() << tip << (base + perp * half) << (base - perp * half);
}

/// 连线选中/点击命中区：沿路径加宽描边，避免只能点中 2px 细线。
inline QPainterPath connectionHitPath(const QPainterPath &path)
{
    QPainterPathStroker stroker;
    stroker.setWidth(kEdgeHitWidth);
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    return stroker.createStroke(path);
}

} // namespace FlowCanvasStyle
