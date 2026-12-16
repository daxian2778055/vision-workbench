#include "ConnectionDragHelper.h"
#include "PortGraphicsItem.h"
#include "Port.h"
#include "PortConnectivity.h"
#include "FlowScene.h"
#include "FlowCanvasStyle.h"
#include <QPainter>
#include <QPen>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QtMath>
#include <cmath>

ConnectionDragHelper::ConnectionDragHelper(FlowScene *scene, QGraphicsItem *parent)
    : QGraphicsObject(parent), m_flowScene(scene)
{
    setZValue(1000);  // 确保在最上层
    hide();
}

void ConnectionDragHelper::startDrag(PortGraphicsItem *sourcePort, const QPointF &startPos)
{
    if (!sourcePort || !sourcePort->port()) return;

    prepareGeometryChange();
    m_sourcePortItem = sourcePort;
    m_startPos = sourcePort->scenePos();
    m_currentPos = startPos;
    m_dragging = true;

    // 设置源端口高亮
    sourcePort->setOpacity(0.7);

    show();
    update();
}

void ConnectionDragHelper::updateDrag(const QPointF &currentPos)
{
    if (!m_dragging) return;

    prepareGeometryChange();
    m_currentPos = currentPos;

    // 磁吸：按当前视图缩放换算约 28 屏幕像素的吸附半径，缩放后手感一致
    PortGraphicsItem *bestCompatible = nullptr;
    PortGraphicsItem *bestInvalid = nullptr;
    if (m_flowScene && m_sourcePortItem) {
        qreal snapRadius = 28.0;
        if (!m_flowScene->views().isEmpty()) {
            const qreal scale = qAbs(m_flowScene->views().constFirst()->transform().m11());
            if (scale > 1e-4)
                snapRadius = 28.0 / scale;
        }
        const QRectF searchRect(currentPos.x() - snapRadius, currentPos.y() - snapRadius,
                                2.0 * snapRadius, 2.0 * snapRadius);
        qreal bestCompatibleDist = snapRadius;
        qreal bestInvalidDist = snapRadius;
        const QList<QGraphicsItem *> items =
            m_flowScene->items(searchRect, Qt::IntersectsItemShape);
        for (QGraphicsItem *item : items) {
            PortGraphicsItem *portItem = dynamic_cast<PortGraphicsItem *>(item);
            if (!portItem || portItem == m_sourcePortItem || !portItem->port())
                continue;
            const QPointF delta = portItem->scenePos() - currentPos;
            const qreal dist = std::hypot(delta.x(), delta.y());
            if (dist > snapRadius)
                continue;
            if (canConnect(m_sourcePortItem->port(), portItem->port())) {
                if (dist < bestCompatibleDist) {
                    bestCompatibleDist = dist;
                    bestCompatible = portItem;
                }
            } else if (dist < bestInvalidDist) {
                bestInvalidDist = dist;
                bestInvalid = portItem;
            }
        }
    }

    if (bestCompatible != m_highlightedPort || bestInvalid != m_invalidPort) {
        clearHighlight();
        if (bestCompatible) {
            highlightTargetPort(bestCompatible);
        } else if (bestInvalid) {
            // 不可连接端口给红色反馈，但不进入 m_highlightedPort（松开不会建线）
            m_invalidPort = bestInvalid;
            m_invalidPort->setOpacity(0.85);
        }
    }

    update();
}

void ConnectionDragHelper::endDrag()
{
    if (!m_dragging) return;

    // 磁吸后即使光标不在端口正中心，释放也按高亮的目标端口建线
    if (m_highlightedPort && m_sourcePortItem) {
        Port *sourcePort = m_sourcePortItem->port();
        Port *targetPort = m_highlightedPort->port();

        if (canConnect(sourcePort, targetPort)) {
            emit connectionCreated(sourcePort, targetPort);
        }
    }

    prepareGeometryChange();
    // 清理状态
    if (m_sourcePortItem) {
        m_sourcePortItem->setOpacity(1.0);
    }
    clearHighlight();

    m_sourcePortItem = nullptr;
    m_highlightedPort = nullptr;
    m_dragging = false;

    hide();
}

void ConnectionDragHelper::cancelDrag()
{
    if (!m_dragging) return;

    prepareGeometryChange();
    // 清理状态
    if (m_sourcePortItem) {
        m_sourcePortItem->setOpacity(1.0);
    }
    clearHighlight();

    m_sourcePortItem = nullptr;
    m_highlightedPort = nullptr;
    m_dragging = false;

    hide();
}

void ConnectionDragHelper::highlightTargetPort(PortGraphicsItem *targetPort)
{
    if (!targetPort) return;

    m_highlightedPort = targetPort;
    targetPort->setOpacity(0.85);
    update();
}

void ConnectionDragHelper::clearHighlight()
{
    if (m_highlightedPort) {
        m_highlightedPort->setOpacity(1.0);
        m_highlightedPort = nullptr;
    }
    if (m_invalidPort) {
        m_invalidPort->setOpacity(1.0);
        m_invalidPort = nullptr;
    }
}

QPointF ConnectionDragHelper::effectiveEndPos() const
{
    if (m_highlightedPort)
        return m_highlightedPort->scenePos();
    if (m_invalidPort)
        return m_invalidPort->scenePos();
    return m_currentPos;
}

QRectF ConnectionDragHelper::boundingRect() const
{
    if (!m_dragging || !m_sourcePortItem) return QRectF();

    const QPointF endPos = effectiveEndPos();
    const FlowCanvasStyle::EdgeGeometry geom = FlowCanvasStyle::edgeGeometry(m_startPos, endPos);
    QRectF bounds = geom.path.boundingRect();
    const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);
    if (!arrow.isEmpty())
        bounds |= arrow.boundingRect();
    return bounds.adjusted(-16, -16, 16, 16);
}

void ConnectionDragHelper::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget)
{
    Q_UNUSED(option);
    Q_UNUSED(widget);

    if (!m_dragging || !m_sourcePortItem) return;

    painter->setRenderHint(QPainter::Antialiasing, true);

    const QPointF endPos = effectiveEndPos();
    const FlowCanvasStyle::EdgeGeometry geom = FlowCanvasStyle::edgeGeometry(m_startPos, endPos);
    QColor lineColor = DRAG_LINE_COLOR;
    if (m_highlightedPort)
        lineColor = VALID_COLOR;
    else if (m_invalidPort)
        lineColor = INVALID_COLOR;

    // 拖拽预览与真实连线共用三次贝塞尔几何
    painter->setPen(QPen(lineColor, 2.0, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(geom.path);

    const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);
    if (!arrow.isEmpty()) {
        painter->setPen(QPen(lineColor, 1.0));
        painter->setBrush(lineColor);
        painter->drawPolygon(arrow);
    }

    // 源端小圆点
    painter->setPen(Qt::NoPen);
    painter->setBrush(lineColor);
    painter->drawEllipse(m_startPos, 3.2, 3.2);

    // 目标端口吸附提示圈（绿色可连接 / 红色不可连接）
    if (m_highlightedPort) {
        const QPointF targetPos = m_highlightedPort->scenePos();
        QColor halo = VALID_COLOR;
        halo.setAlpha(60);
        painter->setPen(Qt::NoPen);
        painter->setBrush(halo);
        painter->drawEllipse(targetPos, 15.0, 15.0);
        painter->setPen(QPen(VALID_COLOR, 2.4));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(targetPos, 11.0, 11.0);
    } else if (m_invalidPort) {
        const QPointF targetPos = m_invalidPort->scenePos();
        painter->setPen(QPen(INVALID_COLOR, 2.0, Qt::DashLine));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(targetPos, 11.0, 11.0);
    }
}

bool ConnectionDragHelper::canConnect(Port *source, Port *target) const
{
    return PortConnectivity::canConnectPorts(source, target, nullptr, true);
}

QColor ConnectionDragHelper::getPortMatchColor(Port *source, Port *target) const
{
    if (!source || !target) return INVALID_COLOR;

    if (canConnect(source, target)) {
        return VALID_COLOR;
    } else {
        return INVALID_COLOR;
    }
}
