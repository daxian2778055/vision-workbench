#pragma once

#include <QGraphicsItem>
#include <QPainterPath>
#include <QPolygonF>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneHoverEvent>

namespace MyProject {
    class Connection;
}

using MyConnection = MyProject::Connection;

class ConnectionGraphicsItem : public QGraphicsItem
{
public:
    ConnectionGraphicsItem(MyConnection *connection, QGraphicsItem *parent = nullptr);
    ~ConnectionGraphicsItem();

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;

    MyConnection *connection() const;
    /// 当前缓存的三次贝塞尔路径（场景坐标），供鹰眼缩略图轻量复用
    const QPainterPath &path() const;

    void updatePath();

protected:
    void contextMenuEvent(QGraphicsSceneContextMenuEvent *event) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override;

private:
    MyConnection *m_connection;
    QPainterPath m_path;
    QPolygonF m_arrow;
    bool m_hovered = false;
};
