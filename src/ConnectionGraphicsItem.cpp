#include "ConnectionGraphicsItem.h"
#include "Connection.h"
#include "Port.h"
#include "FlowScene.h"
#include "FlowCanvasStyle.h"
#include <QPainter>
#include <QMenu>
#include <QAction>
#include <QStyleOptionGraphicsItem>
#include <QStyle>

ConnectionGraphicsItem::ConnectionGraphicsItem(MyConnection *connection, QGraphicsItem *parent)
    : QGraphicsItem(parent), m_connection(connection)
{
    setFlag(QGraphicsItem::ItemIsSelectable);
    setAcceptHoverEvents(true);
    setZValue(-1); // 确保线在算子下面
    // OP-060C：连线按设备坐标缓存；路径/选中/悬停变化经 prepareGeometryChange/update 刷新缓存。
    setCacheMode(QGraphicsItem::DeviceCoordinateCache);
    updatePath();
}

ConnectionGraphicsItem::~ConnectionGraphicsItem()
{
}

QRectF ConnectionGraphicsItem::boundingRect() const
{
    if (m_path.isEmpty())
        return QRectF();
    QRectF bounds = m_path.boundingRect();
    if (!m_arrow.isEmpty())
        bounds |= m_arrow.boundingRect();
    // 覆盖选中/悬停描边宽度与抗锯齿边缘，避免拖动时留下残影
    return bounds.adjusted(-10, -10, 10, 10);
}

QPainterPath ConnectionGraphicsItem::shape() const
{
    // 沿中心线加宽成 14px 命中区，细线也容易点选/右键
    QPainterPath hit = FlowCanvasStyle::connectionHitPath(m_path);
    if (!m_arrow.isEmpty()) {
        QPainterPath arrowPath;
        arrowPath.addPolygon(m_arrow);
        arrowPath.closeSubpath();
        hit.addPath(arrowPath);
    }
    return hit;
}

void ConnectionGraphicsItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget)
{
    Q_UNUSED(widget);
    if (!painter || m_path.isEmpty())
        return;

    painter->setRenderHint(QPainter::Antialiasing, true);
    const QStyle::State st = option ? option->state : QStyle::State_None;
    const bool selected = (st & QStyle::State_Selected) != 0;

    QColor lineColor = FlowCanvasStyle::edgeColor();
    qreal width = 2.2;
    if (m_hovered) {
        lineColor = FlowCanvasStyle::edgeHoverColor();
        width = 2.8;
    }
    if (selected) {
        lineColor = FlowCanvasStyle::edgeSelectedColor();
        width = 3.0;
    }

    // 三次贝塞尔连线 + 与真实末端切线对齐的箭头
    painter->setPen(QPen(lineColor, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(m_path);

    if (!m_arrow.isEmpty()) {
        painter->setPen(QPen(lineColor, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(lineColor);
        painter->drawPolygon(m_arrow);
    }
}

MyConnection *ConnectionGraphicsItem::connection() const
{
    return m_connection;
}

const QPainterPath &ConnectionGraphicsItem::path() const
{
    return m_path;
}

void ConnectionGraphicsItem::updatePath()
{
    if (!m_connection) {
        if (!m_path.isEmpty()) {
            prepareGeometryChange();
            m_path = QPainterPath();
            m_arrow.clear();
            update();
        }
        return;
    }

    Port *sourcePort = m_connection->sourcePort();
    Port *targetPort = m_connection->targetPort();
    if (!sourcePort || !targetPort) {
        if (!m_path.isEmpty()) {
            prepareGeometryChange();
            m_path = QPainterPath();
            m_arrow.clear();
            update();
        }
        return;
    }

    const QPointF sourcePos = sourcePort->position();
    const QPointF targetPos = targetPort->position();
    const FlowCanvasStyle::EdgeGeometry geom = FlowCanvasStyle::edgeGeometry(sourcePos, targetPos);
    const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);

    if (geom.path == m_path && arrow == m_arrow)
        return;

    // QGraphicsItem 几何变化必须先 prepareGeometryChange() 再改 m_path/m_arrow，
    // 否则索引里的旧包围区不会失效，拖拽节点时会留下连线残影。
    prepareGeometryChange();
    m_path = geom.path;
    m_arrow = arrow;
    update();
}

void ConnectionGraphicsItem::contextMenuEvent(QGraphicsSceneContextMenuEvent *event)
{
    FlowScene *scene = dynamic_cast<FlowScene *>(this->scene());
    if (!scene) return;

    QMenu menu;
    QAction *deleteAction = menu.addAction(scene->isEditLocked() ? "锁定中，无法删除" : "Delete Connection");
    deleteAction->setEnabled(!scene->isEditLocked());
    QAction *selectedAction = menu.exec(event->screenPos());
    
    if (!scene->isEditLocked() && selectedAction == deleteAction) {
        scene->removeConnection(m_connection);
    }
}

void ConnectionGraphicsItem::hoverEnterEvent(QGraphicsSceneHoverEvent *event)
{
    m_hovered = true;
    update();
    QGraphicsItem::hoverEnterEvent(event);
}

void ConnectionGraphicsItem::hoverLeaveEvent(QGraphicsSceneHoverEvent *event)
{
    m_hovered = false;
    update();
    QGraphicsItem::hoverLeaveEvent(event);
}
