#include "NodeGraphicsItem.h"
#include "NodeBase.h"
#include "Port.h"
#include "PortGraphicsItem.h"
#include "FlowScene.h"
#include "FlowExecutor.h"
#include "NodeGroupItem.h"
#include "NodeTemplateStore.h"
#include "Connection.h"
#include <QPainter>
#include "ConnectionGraphicsItem.h"
#include "FlowCanvasStyle.h"
#include <QFontMetricsF>
#include <QMenu>
#include <QAction>
#include <QDialog>
#include <QTextEdit>
#include <QVBoxLayout>
#include <QPushButton>
#include <QFont>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QStyleOptionGraphicsItem>
#include <QStyle>
#include <QJsonObject>
#include <QSet>
#include <QScopeGuard>
#include <functional>

using MyConnection = MyProject::Connection;

namespace {
QJsonObject s_copiedParams;

QList<NodeBase *> collectUpstreamNodes(NodeBase *node)
{
    QList<NodeBase *> result;
    QSet<NodeBase *> visited;
    std::function<void(NodeBase *)> walk = [&](NodeBase *n) {
        if (!n || visited.contains(n))
            return;
        visited.insert(n);
        for (Port *in : n->inputPorts()) {
            if (!in)
                continue;
            for (MyConnection *c : in->connections()) {
                NodeBase *src = c ? c->getSourceNode() : nullptr;
                if (src && src != n) {
                    result.append(src);
                    walk(src);
                }
            }
        }
    };
    walk(node);
    return result;
}

QColor withAlpha(QColor c, int alpha)
{
    c.setAlpha(alpha);
    return c;
}

/// 按分类画 20×20 线性图标（相机/图像/靶标/量测/分支/输出），无外部图标资源依赖。
void paintCategoryGlyph(QPainter *p, const QRectF &box, int nodeType, const QColor &color)
{
    auto pt = [&box](qreal x, qreal y) {
        return box.topLeft() + QPointF(x * box.width(), y * box.height());
    };
    auto rect = [&box](qreal x, qreal y, qreal w, qreal h) {
        return QRectF(box.left() + x * box.width(), box.top() + y * box.height(),
                      w * box.width(), h * box.height());
    };

    QPen pen(color, qMax(1.2, box.width() * 0.075), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p->save();
    p->setPen(pen);
    p->setBrush(Qt::NoBrush);

    switch (nodeType) {
    case NodeBase::IMAGE_ACQUISITION: {
        // 相机：机身 + 顶部取景凸起 + 镜头
        p->drawRoundedRect(rect(0.12, 0.30, 0.76, 0.48), 2.2, 2.2);
        p->drawLine(pt(0.38, 0.30), pt(0.42, 0.17));
        p->drawLine(pt(0.42, 0.17), pt(0.62, 0.17));
        p->drawLine(pt(0.62, 0.17), pt(0.66, 0.30));
        p->drawEllipse(pt(0.50, 0.54), box.width() * 0.15, box.height() * 0.15);
        break;
    }
    case NodeBase::IMAGE_PROCESSING: {
        // 图像：画框 + 山形 + 高光点
        p->drawRoundedRect(rect(0.10, 0.16, 0.80, 0.68), 2.0, 2.0);
        p->drawPolyline(QPolygonF() << pt(0.18, 0.72) << pt(0.40, 0.46)
                                    << pt(0.56, 0.62) << pt(0.70, 0.50) << pt(0.84, 0.68));
        p->setBrush(color);
        p->drawEllipse(pt(0.32, 0.34), box.width() * 0.055, box.height() * 0.055);
        break;
    }
    case NodeBase::SHAPE_ANALYSIS: {
        // 形状分析：十字靶标
        p->drawEllipse(QPointF(box.center()), box.width() * 0.26, box.height() * 0.26);
        p->drawLine(pt(0.08, 0.5), pt(0.92, 0.5));
        p->drawLine(pt(0.5, 0.08), pt(0.5, 0.92));
        p->setBrush(color);
        p->drawEllipse(QPointF(box.center()), box.width() * 0.045, box.height() * 0.045);
        break;
    }
    case NodeBase::MEASUREMENT: {
        // 测量：尺寸界线 + 双向箭头
        p->drawLine(pt(0.18, 0.22), pt(0.18, 0.78));
        p->drawLine(pt(0.82, 0.22), pt(0.82, 0.78));
        p->drawLine(pt(0.18, 0.50), pt(0.82, 0.50));
        p->drawLine(pt(0.18, 0.50), pt(0.30, 0.40));
        p->drawLine(pt(0.18, 0.50), pt(0.30, 0.60));
        p->drawLine(pt(0.82, 0.50), pt(0.70, 0.40));
        p->drawLine(pt(0.82, 0.50), pt(0.70, 0.60));
        break;
    }
    case NodeBase::LOGIC: {
        // 逻辑：分支节点连线
        p->drawEllipse(pt(0.22, 0.50), box.width() * 0.10, box.width() * 0.10);
        p->drawEllipse(pt(0.78, 0.26), box.width() * 0.10, box.width() * 0.10);
        p->drawEllipse(pt(0.78, 0.74), box.width() * 0.10, box.width() * 0.10);
        p->drawLine(pt(0.32, 0.50), pt(0.68, 0.26));
        p->drawLine(pt(0.32, 0.50), pt(0.68, 0.74));
        break;
    }
    case NodeBase::OUTPUT: {
        // 输出：托盘 + 外送箭头
        p->drawPolyline(QPolygonF() << pt(0.18, 0.60) << pt(0.18, 0.82)
                                    << pt(0.82, 0.82) << pt(0.82, 0.60));
        p->drawLine(pt(0.50, 0.70), pt(0.50, 0.20));
        p->drawPolyline(QPolygonF() << pt(0.36, 0.34) << pt(0.50, 0.20) << pt(0.64, 0.34));
        break;
    }
    default:
        p->drawEllipse(QPointF(box.center()), box.width() * 0.30, box.width() * 0.30);
        break;
    }
    p->restore();
}
}

NodeGraphicsItem::NodeGraphicsItem(NodeBase *node, QGraphicsItem *parent)
    : QGraphicsItem(parent), m_node(node), m_selected(false)
{
    setFlag(QGraphicsItem::ItemIsMovable);
    setFlag(QGraphicsItem::ItemIsSelectable);
    setFlag(QGraphicsItem::ItemSendsGeometryChanges);
    setAcceptHoverEvents(true);
    // OP-060C：节点卡片按设备坐标缓存，拖拽/平移时未变化的节点直接复用栅格结果；
    // 状态/选中/悬停变化会走 update() 自动失效重绘。
    setCacheMode(QGraphicsItem::DeviceCoordinateCache);
    
    // 旧方案 120 宽卡片由 HalconNode::fromJson 在加载时归一化到当前默认尺寸；
    // 视图构造不再改写模型（否则仅打开/显示就会改变节点尺寸并随保存落盘）。
    m_boundingRect = QRectF(0, 0, node->size().width(), node->size().height());
    const QString tip = node->name().trimmed().isEmpty() ? node->fullName() : node->name();
    setToolTip(tip);
    updatePorts();
}

NodeGraphicsItem::~NodeGraphicsItem()
{
    qDeleteAll(m_portItems.values());
}

QRectF NodeGraphicsItem::boundingRect() const
{
    return m_boundingRect;
}

void NodeGraphicsItem::paintCard(QPainter *painter, const QRectF &rect, const QString &title,
                                 int nodeType, int moduleId, bool enabled,
                                 bool executed, bool success, bool aborted,
                                 bool selected, bool hovered, qreal opacity)
{
    if (!painter || rect.width() <= 1.0 || rect.height() <= 1.0)
        return;

    painter->save();
    painter->setOpacity(qBound(0.0, opacity, 1.0));
    painter->setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing, true);

    QColor accent = FlowCanvasStyle::accentColor(nodeType);
    if (!enabled)
        accent = FlowCanvasStyle::disabledColor();

    QColor border = hovered ? FlowCanvasStyle::cardHoverBorder() : FlowCanvasStyle::cardBorder();
    QColor statusColor = FlowCanvasStyle::idleColor();
    QString statusText = QStringLiteral("就绪");
    if (!enabled) {
        statusColor = FlowCanvasStyle::disabledColor();
        statusText = QStringLiteral("已禁用");
    } else if (aborted) {
        // 被中止/跳过：琥珀色 = 没跑完（既非成功也非失败）
        border = FlowCanvasStyle::abortedColor();
        statusColor = FlowCanvasStyle::abortedColor();
        statusText = QStringLiteral("已跳过");
    } else if (executed) {
        if (success) {
            border = FlowCanvasStyle::okColor();
            statusColor = FlowCanvasStyle::okColor();
            statusText = QStringLiteral("成功");
        } else {
            border = FlowCanvasStyle::ngColor();
            statusColor = FlowCanvasStyle::ngColor();
            statusText = QStringLiteral("失败");
        }
    }
    if (selected)
        border = FlowCanvasStyle::selectedColor();

    const QRectF card = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    const qreal radius = qMin(FlowCanvasStyle::kCornerRadius, card.height() * 0.22);

    // 中性卡片体：状态颜色只用于左侧分类条/细边框/状态点，避免整块红绿降低可读性。
    // OP-060C：去掉每张卡片一次 QPainterPath 构造 + setClipPath（光栅剪裁开销大），
    // 卡片与强调条直接用 drawRoundedRect / 圆角条绘制。
    painter->setPen(Qt::NoPen);
    painter->setBrush(enabled ? (hovered ? FlowCanvasStyle::cardHoverFill() : FlowCanvasStyle::cardFill())
                              : QColor(0x36, 0x38, 0x3c));
    painter->drawRoundedRect(card, radius, radius);

    painter->setBrush(accent);
    painter->drawRoundedRect(QRectF(card.left(), card.top(),
                                    FlowCanvasStyle::kAccentBarWidth, card.height()),
                             2.0, 2.0);

    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(border, selected ? 2.0 : 1.0));
    painter->drawRoundedRect(card, radius, radius);

    const qreal leftPad = FlowCanvasStyle::kAccentBarWidth + 8.0;
    const qreal rightPad = 10.0;
    const qreal iconSize = qMax(16.0, qMin(24.0, card.height() - 32.0));
    const QRectF iconRect(card.left() + leftPad, card.top() + 9.0, iconSize, iconSize);
    painter->setPen(QPen(withAlpha(accent, enabled ? 120 : 80), 1.0));
    painter->setBrush(withAlpha(accent, enabled ? 44 : 24));
    painter->drawRoundedRect(iconRect, 5.0, 5.0);
    paintCategoryGlyph(painter, iconRect.adjusted(3.0, 3.0, -3.0, -3.0), nodeType,
                       enabled ? accent.lighter(145) : FlowCanvasStyle::disabledColor());

    // OP-060C：字体与度量对象为进程内常量（仅取决于字族/字号/粗细），
    // 避免每张卡片每次重绘都构造 QFont/QFontMetricsF 与做无谓的 elidedText 布局。
    static const QFont titleFont = []() {
        QFont font;
        font.setFamilies({QStringLiteral("Microsoft YaHei UI"),
                          QStringLiteral("Microsoft YaHei"),
                          QStringLiteral("Segoe UI")});
        font.setPointSizeF(9.5);
        font.setBold(true);
        return font;
    }();
    static const QFont subFont = []() {
        QFont font = titleFont;
        font.setBold(false);
        font.setPointSizeF(8.0);
        return font;
    }();
    static const QFontMetricsF titleMetrics(titleFont);
    static const QFontMetricsF subMetrics(subFont);
    auto fitText = [](const QFontMetricsF &metrics, const QString &text, qreal width) {
        return metrics.horizontalAdvance(text) <= width
                   ? text
                   : metrics.elidedText(text, Qt::ElideRight, width);
    };
    const qreal titleLeft = iconRect.right() + 8.0;
    const qreal titleWidth = qMax(10.0, card.right() - rightPad - titleLeft);
    const QString displayTitle = title.trimmed().isEmpty() ? QStringLiteral("未命名") : title.trimmed();
    painter->setFont(titleFont);
    painter->setPen(enabled ? FlowCanvasStyle::titleColor() : FlowCanvasStyle::titleDisabledColor());
    painter->drawText(QRectF(titleLeft, card.top() + 9.0, titleWidth, iconSize),
                      Qt::AlignLeft | Qt::AlignVCenter, fitText(titleMetrics, displayTitle, titleWidth));

    // 第二行：运行状态点 + 状态文字，右侧模块号徽标
    const qreal row2Y = card.bottom() - 24.0;
    painter->setPen(QPen(QColor(255, 255, 255, enabled ? 22 : 14), 1.0));
    painter->drawLine(QPointF(card.left() + leftPad, row2Y - 4.0),
                      QPointF(card.right() - rightPad, row2Y - 4.0));

    const QPointF dotPos(card.left() + leftPad + 3.0, row2Y + 8.0);
    painter->setPen(Qt::NoPen);
    painter->setBrush(statusColor);
    painter->drawEllipse(dotPos, 3.0, 3.0);

    painter->setFont(subFont);

    const qreal statusLeft = dotPos.x() + 7.0;
    const qreal badgeReserve = moduleId >= 0 ? 32.0 : 0.0;
    const qreal statusWidth = qMax(12.0, card.right() - rightPad - badgeReserve - statusLeft);
    painter->setPen(enabled ? FlowCanvasStyle::secondaryTextColor() : FlowCanvasStyle::disabledColor());
    painter->drawText(QRectF(statusLeft, row2Y, statusWidth, 16.0),
                      Qt::AlignLeft | Qt::AlignVCenter,
                      fitText(subMetrics, statusText, statusWidth));

    if (moduleId >= 0) {
        const QString idText = QStringLiteral("#%1").arg(moduleId);
        const qreal badgeWidth = subMetrics.horizontalAdvance(idText) + 10.0;
        const QRectF badge(card.right() - rightPad - badgeWidth, row2Y - 1.0, badgeWidth, 16.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(FlowCanvasStyle::badgeBackground());
        painter->drawRoundedRect(badge, 4.0, 4.0);
        painter->setPen(enabled ? FlowCanvasStyle::secondaryTextColor()
                                : FlowCanvasStyle::disabledColor());
        painter->drawText(badge, Qt::AlignCenter, idText);
    }

    painter->restore();
}

QPixmap NodeGraphicsItem::renderDragPixmap(const QString &title, int nodeType)
{
    // 2x 物理分辨率 + DPR=2：高 DPI 屏幕清晰，逻辑尺寸始终是卡片 + 透明边距。
    constexpr qreal kScale = 2.0;
    const qreal margin = FlowCanvasStyle::kCardMargin;
    const QSizeF logicalSize(FlowCanvasStyle::kNodeWidth + 2.0 * margin,
                             FlowCanvasStyle::kNodeHeight + 2.0 * margin);
    QPixmap pixmap(QSize(qRound(logicalSize.width() * kScale),
                         qRound(logicalSize.height() * kScale)));
    if (pixmap.isNull())
        return pixmap;
    pixmap.setDevicePixelRatio(kScale);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    paintCard(&painter, QRectF(margin, margin, FlowCanvasStyle::kNodeWidth,
                               FlowCanvasStyle::kNodeHeight),
              title, nodeType, -1, true, false, false, false, false, false, 0.82);
    return pixmap;
}

void NodeGraphicsItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget)
{
    Q_UNUSED(widget);
    if (!m_node)
        return;
    const bool selected = m_selected
                          || (option && (option->state & QStyle::State_Selected));
    const QString title = m_node->name().trimmed().isEmpty() ? m_node->fullName() : m_node->name();
    paintCard(painter, m_boundingRect, title, static_cast<int>(m_node->type()),
              m_node->moduleId(), m_node->isEnabled(), m_node->hasExecuted(),
              m_node->executionSuccess(), m_node->executionAborted(),
              selected, m_hovered, 1.0);
}

NodeBase *NodeGraphicsItem::node() const
{
    return m_node;
}

PortGraphicsItem *NodeGraphicsItem::getPortGraphicsItem(Port *port) const
{
    return m_portItems.value(port, nullptr);
}

void NodeGraphicsItem::updatePosition()
{
    setPos(m_node->position());
}

void NodeGraphicsItem::syncNodeGeometry()
{
    if (!m_node)
        return;
    m_node->setPosition(pos());
    FlowScene *scene = dynamic_cast<FlowScene *>(this->scene());
    if (!scene)
        return;
    for (Port *port : m_node->inputPorts()) {
        PortGraphicsItem *portItem = m_portItems.value(port, nullptr);
        if (portItem)
            port->setPosition(portItem->mapToScene(QPointF(0, 0)));
        for (MyConnection *conn : port->connections()) {
            if (ConnectionGraphicsItem *connItem = scene->getGraphicsItemForConnection(conn))
                connItem->updatePath();
        }
    }
    for (Port *port : m_node->outputPorts()) {
        PortGraphicsItem *portItem = m_portItems.value(port, nullptr);
        if (portItem)
            port->setPosition(portItem->mapToScene(QPointF(0, 0)));
        for (MyConnection *conn : port->connections()) {
            if (ConnectionGraphicsItem *connItem = scene->getGraphicsItemForConnection(conn))
                connItem->updatePath();
        }
    }
}

void NodeGraphicsItem::updatePorts()
{
    // Remove existing port items
    qDeleteAll(m_portItems.values());
    m_portItems.clear();
    
    // Create input ports (left side)
    int inputCount = m_node->inputPorts().size();
    for (int i = 0; i < inputCount; ++i) {
        Port *port = m_node->inputPorts()[i];
        PortGraphicsItem *portItem = new PortGraphicsItem(port, this);
        portItem->setPos(0, (i + 1) * (m_boundingRect.height() / (inputCount + 1)));
        m_portItems[port] = portItem;
        // Set port position in scene coordinates
        port->setPosition(portItem->mapToScene(QPointF(0, 0)));
    }
    
    // Create output ports (right side)
    int outputCount = m_node->outputPorts().size();
    for (int i = 0; i < outputCount; ++i) {
        Port *port = m_node->outputPorts()[i];
        PortGraphicsItem *portItem = new PortGraphicsItem(port, this);
        portItem->setPos(m_boundingRect.width(), (i + 1) * (m_boundingRect.height() / (outputCount + 1)));
        m_portItems[port] = portItem;
        // Set port position in scene coordinates
        port->setPosition(portItem->mapToScene(QPointF(0, 0)));
    }
}

void NodeGraphicsItem::mousePressEvent(QGraphicsSceneMouseEvent *event)
{
    m_pressPos = pos();
    m_pushedMoveUndo = false;
    // P2 复核：两阶段撤销改为"松开且真移动才压栈"。原实现按下即入撤销栈
    // （无条件清 redo），单击节点选中（未移动）只 dropLastUndoSnapshot 不恢复 redo
    // ⇒ 撤销后只是点一下节点就永久丢失重做。按下时只存快照，不入栈。
    m_pressSnapshot = QJsonObject();
    if (FlowScene *scene = dynamic_cast<FlowScene *>(this->scene())) {
        if (!scene->isEditLocked())
            m_pressSnapshot = scene->currentSceneSnapshot();
    }
    QGraphicsItem::mousePressEvent(event);
}

void NodeGraphicsItem::mouseMoveEvent(QGraphicsSceneMouseEvent *event)
{
    QGraphicsItem::mouseMoveEvent(event);
    FlowScene *scene = dynamic_cast<FlowScene *>(this->scene());
    if (!scene)
        return;
    for (QGraphicsItem *it : scene->selectedItems()) {
        if (auto *n = dynamic_cast<NodeGraphicsItem *>(it))
            n->syncNodeGeometry();
    }
    // 只依赖 QGraphicsItem 自身的旧/新包围区刷新 + 相连连线的局部 updatePath；
    // 不再调用 scene->update() 触发整场重绘（多节点流程拖拽时这是主要帧耗时来源）。
}

void NodeGraphicsItem::hoverEnterEvent(QGraphicsSceneHoverEvent *event)
{
    m_hovered = true;
    update();
    QGraphicsItem::hoverEnterEvent(event);
}

void NodeGraphicsItem::hoverLeaveEvent(QGraphicsSceneHoverEvent *event)
{
    m_hovered = false;
    update();
    QGraphicsItem::hoverLeaveEvent(event);
}

void NodeGraphicsItem::mouseReleaseEvent(QGraphicsSceneMouseEvent *event)
{
    QGraphicsItem::mouseReleaseEvent(event);
    // 移动结束：仅当真移动过才把"移动前"快照压栈（一次 Ctrl+Z 即回到按下前）；
    // 无移动则什么也不做——不清 redo、不误删别人的撤销点。
    if ((pos() - m_pressPos).manhattanLength() > 1.0) {
        if (FlowScene *scene = dynamic_cast<FlowScene *>(this->scene())) {
            if (!m_pressSnapshot.isEmpty())
                scene->pushUndoSnapshot(m_pressSnapshot);
            // 该算子若属于某个分组：框体要跟着收拢/长大，否则拖完算子后组框与成员就对不上了
            if (NodeGroupItem *group = scene->groupOfNode(m_node))
                group->fitToMembers();
        }
    }
    m_pressSnapshot = QJsonObject();
}

void NodeGraphicsItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent *event)
{
    QGraphicsItem::mouseDoubleClickEvent(event);
    if (auto *scene = dynamic_cast<FlowScene *>(this->scene()))
        scene->requestNodeEdit(m_node);
}

void NodeGraphicsItem::contextMenuEvent(QGraphicsSceneContextMenuEvent *event)
{
    FlowScene *scene = dynamic_cast<FlowScene *>(this->scene());
    if (!scene) return;

    const bool locked = scene->isEditLocked();
    const QList<NodeBase *> multi = scene->selectedNodes();
    const bool batch = multi.size() > 1;
    QMenu menu;

    QAction *editAction = menu.addAction(QStringLiteral("编辑模块…"));
    menu.addSeparator();
    QAction *batchEnableAction = nullptr;
    QAction *batchDisableAction = nullptr;
    QAction *batchDeleteAction = nullptr;
    if (batch) {
        batchEnableAction = menu.addAction(QStringLiteral("启用所选 (%1)").arg(multi.size()));
        batchDisableAction = menu.addAction(QStringLiteral("禁用所选 (%1)").arg(multi.size()));
        batchDeleteAction = menu.addAction(QStringLiteral("删除所选 (%1)").arg(multi.size()));
        batchEnableAction->setEnabled(!locked);
        batchDisableAction->setEnabled(!locked);
        batchDeleteAction->setEnabled(!locked);
        menu.addSeparator();
    }

    // 执行相关
    QAction *executeToHereAction = menu.addAction(QStringLiteral("执行到此处"));
    executeToHereAction->setEnabled(!locked);
    QAction *executeFromHereAction = menu.addAction(QStringLiteral("从此处执行"));
    executeFromHereAction->setEnabled(!locked);
    QAction *executeSingleNodeAction = menu.addAction(QStringLiteral("仅执行此算子"));
    executeSingleNodeAction->setEnabled(!locked);
    // 与「仅执行此算子」的区别：会先作废本算子及下游缓存，因此下游拿到的是新值而非上一轮残留
    QAction *recomputeDownstreamAction = menu.addAction(QStringLiteral("重算此算子及下游"));
    recomputeDownstreamAction->setEnabled(!locked);
    menu.addSeparator();

    // 编辑相关
    QAction *renameAction = menu.addAction(locked ? "锁定中，无法重命名" : QStringLiteral("重命名..."));
    renameAction->setEnabled(!locked);
    QAction *copyAction = menu.addAction(locked ? "锁定中，无法复制" : QStringLiteral("复制"));
    copyAction->setEnabled(!locked);
    QAction *copyParamsAction = menu.addAction(QStringLiteral("复制参数"));
    copyParamsAction->setEnabled(!locked);
    QAction *pasteParamsAction = menu.addAction(QStringLiteral("粘贴参数"));
    pasteParamsAction->setEnabled(!locked && !s_copiedParams.isEmpty());
    menu.addSeparator();

    // 算子模板：把一个算子（类型 + 全部参数）存成命名模板，之后可插进任意流程/工程。
    // 与"复制"的区别：复制只在同一流程内、且带位置偏移；模板是跨流程跨会话的。
    QAction *saveTemplateAction = menu.addAction(locked ? "锁定中，无法保存模板"
                                                        : QStringLiteral("另存为算子模板..."));
    saveTemplateAction->setEnabled(!locked);
    QMenu *templateMenu = menu.addMenu(QStringLiteral("插入算子模板"));
    const QStringList templateNames = NodeTemplateStore::instance().names();
    if (templateNames.isEmpty()) {
        QAction *emptyAction = templateMenu->addAction(QStringLiteral("(暂无模板)"));
        emptyAction->setEnabled(false);
    } else {
        for (const QString &templateName : templateNames) {
            QAction *act = templateMenu->addAction(templateName);
            act->setData(templateName);   // 动作自带模板名，处理时无需再查表
        }
    }
    menu.addSeparator();

    // 启用/禁用
    QAction *toggleAction = menu.addAction(m_node->isEnabled() ? QStringLiteral("禁用") : QStringLiteral("启用"));
    toggleAction->setEnabled(!locked);
    QAction *disableUpstreamAction = menu.addAction(QStringLiteral("禁用上游链路"));
    disableUpstreamAction->setEnabled(!locked);
    menu.addSeparator();

    // 查看相关
    QAction *viewOutputAction = menu.addAction(QStringLiteral("查看输出数据"));
    QAction *viewHelpAction = menu.addAction(QStringLiteral("查看帮助 (F1)"));
    menu.addSeparator();

    // 删除
    QAction *deleteAction = menu.addAction(locked ? "锁定中，无法删除" : QStringLiteral("删除"));
    deleteAction->setEnabled(!locked);

    QAction *selectedAction = menu.exec(event->screenPos());
    if (!selectedAction) return;

    if (batch && selectedAction == batchEnableAction && !locked) {
        scene->setSelectedNodesEnabled(true);
        return;
    }
    if (batch && selectedAction == batchDisableAction && !locked) {
        scene->setSelectedNodesEnabled(false);
        return;
    }
    if (batch && selectedAction == batchDeleteAction && !locked) {
        scene->deleteSelectedItems();
        return;
    }
    if (selectedAction == editAction) {
        scene->requestNodeEdit(m_node);
    } else if (selectedAction == renameAction && !locked) {
        bool ok = false;
        const QString newName = QInputDialog::getText(
            nullptr, QStringLiteral("重命名算子"),
            QStringLiteral("新名称:"), QLineEdit::Normal, m_node->name(), &ok);
        if (ok && !newName.trimmed().isEmpty()) {
            scene->recordUndo();   // 重命名也要能 Ctrl+Z 撤销（P2）
            m_node->setName(newName.trimmed());
            update();
        }
    } else if (selectedAction == copyAction && !locked) {
        NodeBase *clone = scene->duplicateNode(m_node);
        if (clone) {
            NodeGraphicsItem *cloneItem = scene->getGraphicsItemForNode(clone);
            if (cloneItem) cloneItem->setSelected(true);
        }
    } else if (selectedAction == copyParamsAction && !locked) {
        const QJsonObject json = m_node->toJson();
        s_copiedParams = json.value(QStringLiteral("params")).toObject();
    } else if (selectedAction == pasteParamsAction && !locked && !s_copiedParams.isEmpty()) {
        QJsonObject json = m_node->toJson();
        json.insert(QStringLiteral("params"), s_copiedParams);
        scene->recordUndo();   // 粘贴参数纳入撤销栈（P2）
        m_node->fromJson(json);
        update();
    } else if (selectedAction == saveTemplateAction && !locked) {
        bool ok = false;
        const QString templateName = QInputDialog::getText(
            nullptr, QStringLiteral("另存为算子模板"),
            QStringLiteral("模板名称:"), QLineEdit::Normal, m_node->name(), &ok).trimmed();
        if (ok && !templateName.isEmpty()) {
            QString error;
            // 同名直接覆盖：想改就叫同一个名字再存，比"先删后存"少一步
            if (!NodeTemplateStore::instance().saveFromNode(templateName, m_node, &error)) {
                QMessageBox::warning(nullptr, QStringLiteral("保存模板失败"), error);
            }
        }
    } else if (selectedAction && selectedAction->parent() == templateMenu) {
        // 「插入算子模板」子菜单：动作的 data 就是模板名
        const QString templateName = selectedAction->data().toString();
        if (!templateName.isEmpty()) {
            NodeBase *inserted = scene->createNodeFromTemplate(templateName,
                                                               mapToScene(event->pos()));
            if (inserted) {
                NodeGraphicsItem *insertedItem = scene->getGraphicsItemForNode(inserted);
                if (insertedItem) insertedItem->setSelected(true);
            } else {
                QMessageBox::warning(
                    nullptr, QStringLiteral("插入模板失败"),
                    QStringLiteral("模板「%1」无法实例化：对应的算子类型可能已不存在。")
                        .arg(templateName));
            }
        }
    } else if (selectedAction == toggleAction && !locked) {
        scene->recordUndo();   // 单节点启停纳入撤销栈（P2）
        m_node->setEnabled(!m_node->isEnabled());
        update();
    } else if (selectedAction == disableUpstreamAction && !locked) {
        scene->recordUndo();   // 批量禁用上游纳入撤销栈（P2）
        for (NodeBase *node : collectUpstreamNodes(m_node)) {
            node->setEnabled(false);
        }
        scene->update();
    } else if (selectedAction == executeToHereAction && !locked) {
        scene->requestExecuteToHere(m_node);
    } else if (selectedAction == executeFromHereAction && !locked) {
        scene->requestExecuteFromHere(m_node);
    } else if (selectedAction == executeSingleNodeAction && !locked) {
        // 与 worker 轮/本地执行统一闸门；无归属执行器（独立场景/测试）时保持原行为。
        FlowExecutor *exec = m_node->ownerExecutor();
        if (exec && !exec->beginLocalExecution())
            return;
        const auto localExecutionGate = qScopeGuard([exec] {
            if (exec) exec->endLocalExecution();
        });
        m_node->execute();
    } else if (selectedAction == recomputeDownstreamAction && !locked) {
        scene->requestRecomputeFrom(m_node);
    } else if (selectedAction == viewOutputAction) {
        scene->requestNodeOutputData(m_node);
    } else if (selectedAction == viewHelpAction) {
        scene->requestNodeHelp(m_node);
    } else if (selectedAction == deleteAction && !locked) {
        scene->removeNode(m_node);
    }
}
