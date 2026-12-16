#pragma once

#include <QGraphicsItem>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
#include <QRectF>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneHoverEvent>

class NodeBase;
class Port;
class PortGraphicsItem;

class NodeGraphicsItem : public QGraphicsItem
{
public:
    NodeGraphicsItem(NodeBase *node, QGraphicsItem *parent = nullptr);
    ~NodeGraphicsItem();

    QRectF boundingRect() const override;
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;

    NodeBase *node() const;
    PortGraphicsItem *getPortGraphicsItem(Port *port) const;

    void updatePosition();
    void updatePorts();
    /// 把图形位置写回节点并刷新端口/连线
    void syncNodeGeometry();

    /// 节点卡片统一绘制入口（画布图元 / 拖拽幽灵 / 落点预览共用一套视觉 token）。
    /// nodeType 取 NodeBase::NodeType 的整数值；moduleId < 0 时不绘制模块号徽标。
    static void paintCard(QPainter *painter, const QRectF &rect, const QString &title,
                          int nodeType, int moduleId, bool enabled,
                          bool executed, bool success, bool aborted,
                          bool selected, bool hovered = false, qreal opacity = 1.0);

    /// 工具箱拖拽时显示的半透明节点卡片（与落点预览/画布节点同源绘制）。
    static QPixmap renderDragPixmap(const QString &title, int nodeType);

protected:
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent *event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent *event) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override;

public:
    bool m_selected; // 选中状态

private:
    NodeBase *m_node;
    QMap<Port *, PortGraphicsItem *> m_portItems;
    QRectF m_boundingRect;
    QPointF m_pressPos;        /// 鼠标按下时的位置（移动撤销判断）
    QJsonObject m_pressSnapshot;  /// 按下时的场景快照；仅松开且真移动时才压入撤销栈
    bool m_pushedMoveUndo = false;  /// 保留字段兼容（现松开时才压栈，恒为 false 路径不使用）
    bool m_hovered = false;        /// 悬停高亮（仅重绘自身，不触发整场刷新）
};
