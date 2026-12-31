#include "FlowScene.h"
#include "FixtureValidation.h"   // 切片 B 夹具族首抽：夹具校验与降级的唯一口径（判据见头件）
#include "NodeTemplateStore.h"
#include "NodeFactory.h"
#include "NodeRegistry.h"
#include "NodeBase.h"
#include "Port.h"
#include "Connection.h"
#include "PortConnectivity.h"
#include "NodeGraphicsItem.h"
#include "PortGraphicsItem.h"
#include "ConnectionGraphicsItem.h"
#include "ConnectionDragHelper.h"
#include "FlowCanvasStyle.h"
#include "ProjectManager.h"
#include "PlanNodeFactory.h"
#include "CommentGraphicsItem.h"
#include "NodeGroupItem.h"
#include "AppLog.h"
#include "MvsImageSourceNode.h"    // AH7g：相机后台任务未排空时延后析构
#include "CameraTaskLedger.h"
#include <QTimer>
#include <QMimeData>
#include <QDrag>
#include <QPainter>
#include <QMutexLocker>
#include <QThread>
#include <cmath>
#include <QGraphicsView>
#include <QKeyEvent>
#include <QMenu>
#include <QGraphicsSceneContextMenuEvent>
#include <QJsonArray>
#include <QSet>

namespace {

/// FR2.5 闭环检测：判断从 from 出发沿已有连线的出边能否到达 to。
/// 新增 source→target 会形成环路，当且仅当 target 已能沿出边到达 source。
bool reachesNodeByOutgoingEdges(NodeBase *from, NodeBase *to)
{
    if (!from || !to)
        return false;
    if (from == to)
        return true;

    QSet<NodeBase *> visited;
    QList<NodeBase *> stack;
    visited.insert(from);
    stack.append(from);

    while (!stack.isEmpty()) {
        NodeBase *cur = stack.takeLast();
        for (Port *outPort : cur->outputPorts()) {
            for (MyProject::Connection *conn : outPort->connections()) {
                Port *dstPort = conn ? conn->targetPort() : nullptr;
                NodeBase *next = dstPort ? dstPort->node() : nullptr;
                if (!next)
                    continue;
                if (next == to)
                    return true;
                if (!visited.contains(next)) {
                    visited.insert(next);
                    stack.append(next);
                }
            }
        }
    }
    return false;
}

/// 工具面板拖入 mime 的统一解析（dragEnter/dragMove/drop 共用）。
bool resolveToolDropMime(const QMimeData *mime, NodeBase::NodeType &type, QString &nodeName)
{
    if (!mime)
        return false;
    const QString paletteMime = NodeFactory::toolPaletteMimeFormat();
    bool ok = false;
    if (mime->hasFormat(paletteMime)) {
        const QString id = QString::fromUtf8(mime->data(paletteMime)).trimmed();
        ok = NodeFactory::resolvePaletteToolId(id, type, nodeName);
    }
    if (!ok && mime->hasText())
        ok = NodeFactory::parseDropMimeText(mime->text().trimmed(), type, nodeName);
    return ok;
}

/// 工具面板拖入时的落点预览图元（z=900，位于节点之上、连线拖拽辅助之下）：
/// 半透明节点卡片 + 自动连线三次贝塞尔预览 + 对齐辅助线。不拦截任何鼠标事件。
class FlowDropPreviewItem : public QGraphicsItem
{
public:
    FlowDropPreviewItem()
    {
        setZValue(900);
        setAcceptedMouseButtons(Qt::NoButton);
        setFlag(QGraphicsItem::ItemIsSelectable, false);
    }

    void setPreview(const QRectF &card, const QString &title, int nodeType,
                    bool hasEdge, const QPointF &srcPos, const QPointF &dstPos,
                    bool showGuide, const QLineF &guide)
    {
        if (m_valid && m_card == card && m_title == title && m_nodeType == nodeType
            && m_hasEdge == hasEdge && m_edgeSrc == srcPos && m_edgeDst == dstPos
            && m_showGuide == showGuide && m_guide == guide) {
            return;
        }
        prepareGeometryChange();
        m_valid = true;
        m_card = card;
        m_title = title;
        m_nodeType = nodeType;
        m_hasEdge = hasEdge;
        m_edgeSrc = srcPos;
        m_edgeDst = dstPos;
        m_showGuide = showGuide;
        m_guide = guide;
        update();
    }

    QRectF boundingRect() const override
    {
        if (!m_valid)
            return QRectF();
        QRectF bounds = m_card.adjusted(-FlowCanvasStyle::kCardMargin - 2.0,
                                        -FlowCanvasStyle::kCardMargin - 2.0,
                                        FlowCanvasStyle::kCardMargin + 2.0,
                                        FlowCanvasStyle::kCardMargin + 2.0);
        if (m_hasEdge) {
            const FlowCanvasStyle::EdgeGeometry geom =
                FlowCanvasStyle::edgeGeometry(m_edgeSrc, m_edgeDst);
            bounds |= geom.path.boundingRect().adjusted(-12, -12, 12, 12);
            const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);
            if (!arrow.isEmpty())
                bounds |= arrow.boundingRect();
        }
        if (m_showGuide) {
            bounds |= QRectF(m_guide.p1(), m_guide.p2()).normalized()
                          .adjusted(-6, -6, 6, 6);
        }
        return bounds;
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override
    {
        Q_UNUSED(option);
        Q_UNUSED(widget);
        if (!painter || !m_valid)
            return;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::TextAntialiasing, true);

        if (m_showGuide) {
            QPen guidePen(QColor(0x4a, 0xc4, 0xff, 150), 1.0, Qt::DashLine);
            guidePen.setDashPattern({4.0, 4.0});
            painter->setPen(guidePen);
            painter->drawLine(m_guide);
        }

        if (m_hasEdge) {
            const FlowCanvasStyle::EdgeGeometry geom =
                FlowCanvasStyle::edgeGeometry(m_edgeSrc, m_edgeDst);
            QPen edgePen(FlowCanvasStyle::edgeValidColor(), 1.8,
                         Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
            edgePen.setDashPattern({6.0, 4.0});
            painter->setPen(edgePen);
            painter->setBrush(Qt::NoBrush);
            painter->drawPath(geom.path);
            const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);
            if (!arrow.isEmpty()) {
                painter->setPen(QPen(FlowCanvasStyle::edgeValidColor(), 1.0));
                painter->setBrush(FlowCanvasStyle::edgeValidColor());
                painter->drawPolygon(arrow);
            }
            painter->setPen(QPen(FlowCanvasStyle::edgeValidColor(), 2.2));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(m_edgeDst, 10.0, 10.0);
        }

        NodeGraphicsItem::paintCard(painter, m_card, m_title, m_nodeType, -1,
                                    true, false, false, false, false, false, 0.82);
        painter->restore();
    }

private:
    bool m_valid = false;
    QRectF m_card;
    QString m_title;
    int m_nodeType = 0;
    bool m_hasEdge = false;
    QPointF m_edgeSrc;
    QPointF m_edgeDst;
    bool m_showGuide = false;
    QLineF m_guide;
};

} // namespace

FlowScene::FlowScene(QObject *parent)
    : QGraphicsScene(parent)
{
    m_aliveBlock = std::make_shared<FlowSceneAliveBlock>();   // 段二：每场景一块（析构体首 markGone；executor 借 shared_ptr）
    setSceneRect(0, 0, 10000, 10000);
    m_dragHelper = new ConnectionDragHelper(this);
    addItem(m_dragHelper);
    connect(m_dragHelper, &ConnectionDragHelper::connectionCreated, this,
            [this](Port *source, Port *target) {
                if (isEditLocked())
                    return;
                MyProject::Connection *connection = createConnection(source, target);
                if (connection) {
                    ConnectionGraphicsItem *connItem = getGraphicsItemForConnection(connection);
                    if (connItem)
                        connItem->updatePath();
                }
            });
}

void FlowScene::requestNodeHelp(NodeBase *node)
{
    if (node)
        emit nodeHelpRequested(node);
}

void FlowScene::requestNodeOutputData(NodeBase *node)
{
    if (node)
        emit nodeOutputDataRequested(node);
}

void FlowScene::requestExecuteToHere(NodeBase *node)
{
    if (node)
        emit executeToHereRequested(node);
}

void FlowScene::requestExecuteFromHere(NodeBase *node)
{
    if (node)
        emit executeFromHereRequested(node);
}

void FlowScene::requestExecuteNode(NodeBase *node)
{
    if (node)
        emit executeNodeRequested(node);
}

void FlowScene::requestRecomputeFrom(NodeBase *node)
{
    if (node)
        emit recomputeFromRequested(node);
}

void FlowScene::requestNodeEdit(NodeBase *node)
{
    if (node)
        emit nodeEditRequested(node);
}

bool FlowScene::s_danglingSnapshotAssertEnabled = true;   // M-2：默认开启（生产必须暴露顺序错误）

FlowScene::~FlowScene()
{
    // 段二：析构**体首动作**——在本场景自己的存活块上落墓碑（块写锁）。
    // 在飞捕获持块读锁 ⇒ 写锁被挡住：场景销毁等在飞快照完成才推进（取快照与销毁不并发）。
    // 身份认领只对本场景到的块（别的场景块不沾；换绑后的块随其当值场景表态）。
    if (m_aliveBlock)
        m_aliveBlock->markGone(this);
    // N-2：仍有存活快照时销毁场景 = 调用方顺序错误（必须先停执行器 / setFlowScene(nullptr)）。
    // 此时节点会随 QObject 父子机制一并析构，而执行线程仍持其指针 → 这里把"静默约定"变成可见错误：
    // 告警 + 断言（Debug 构建暴露，Release 只留告警）。句柄侧已用弱引用兜住"场景先亡"的 UAF。
    {
        QMutexLocker locker(&m_graphMutex);
        if (m_liveSnapshotCount > 0) {
            const int live = m_liveSnapshotCount;
            locker.unlock();
            qWarning() << "FlowScene destroyed while" << live
                       << "graph snapshot(s) alive — stop executors (setFlowScene(nullptr)) before "
                          "destroying the scene, otherwise the executor may touch destroyed nodes.";
            // M-2：默认断言（Debug 暴露顺序错误）；仅"刻意制造场景先亡"的用例临时关闭
            if (s_danglingSnapshotAssertEnabled)
                Q_ASSERT(live == 0);
        }
    }
    // AH8f：墓碑节点已 setParent(nullptr)，只能由 flushRetired 删除。场景析构前给
    // 相机后台任务一次有界排空机会，正常路径仍可释放；超时则墓碑故意泄漏，
    // 绝不让 ~QObject 递归删掉仍被 QThreadPool 任务使用的节点（UAF）。
    CameraTaskLedger::waitDrained(CameraTaskLedger::drainTimeoutMs());
    clearScene();
}

void FlowScene::drawBackground(QPainter *painter, const QRectF &rect)
{
    // VM 4.4 流程画布实测（vm_main.png，y=300 逐像素扫描）：底色 #46474a，
    // 叠加 #424245 的细网格（约 4px 间距）。原 #1e1e21 + 20px 网格比 VM 暗一档、网格也更疏。
    const QColor bg(0x46, 0x47, 0x4a);
    const QColor gridLine(0x42, 0x42, 0x45);
    painter->fillRect(rect, bg);

    // OP-060C/WS-22：4px 细网格在视野内可达数百条线。原实现用 QPainter::drawLines 逐条描边
    // （120 节点视口实测 15–27 ms/帧，占整帧七成以上，是 FlowCanvasTest 帧耗时门偶发超时的
    // 根因）；改为把网格线换算到设备坐标后按 1px 矩形填充（无抗锯齿），像素位置与原实现一致。
    const bool aaWasOn = painter->testRenderHint(QPainter::Antialiasing);
    painter->setRenderHint(QPainter::Antialiasing, false);
    const QTransform toDevice = painter->worldTransform();
    constexpr qreal grid = 4.0;
    if (toDevice.type() <= QTransform::TxScale) {
        const qreal sx = toDevice.m11();
        const qreal sy = toDevice.m22();
        const qreal dx = toDevice.dx();
        const qreal dy = toDevice.dy();
        const int top = static_cast<int>(std::floor(sy * rect.top() + dy));
        const int bottom = static_cast<int>(std::floor(sy * rect.bottom() + dy));
        const int left = static_cast<int>(std::floor(sx * rect.left() + dx));
        const int right = static_cast<int>(std::floor(sx * rect.right() + dx));
        painter->save();
        painter->setWorldTransform(QTransform());
        for (qreal x = std::floor(rect.left() / grid) * grid; x <= rect.right(); x += grid) {
            const int devX = static_cast<int>(std::floor(sx * x + dx));
            painter->fillRect(QRect(devX, top, 1, bottom - top + 1), gridLine);
        }
        for (qreal y = std::floor(rect.top() / grid) * grid; y <= rect.bottom(); y += grid) {
            const int devY = static_cast<int>(std::floor(sy * y + dy));
            painter->fillRect(QRect(left, devY, right - left + 1, 1), gridLine);
        }
        painter->restore();
    } else {
        painter->setPen(QPen(gridLine, 0));
        QVector<QLineF> lines;
        lines.reserve(int((rect.width() + rect.height()) / grid) + 8);
        for (qreal x = std::floor(rect.left() / grid) * grid; x <= rect.right(); x += grid)
            lines.append(QLineF(x, rect.top(), x, rect.bottom()));
        for (qreal y = std::floor(rect.top() / grid) * grid; y <= rect.bottom(); y += grid)
            lines.append(QLineF(rect.left(), y, rect.right(), y));
        if (!lines.isEmpty())
            painter->drawLines(lines.constData(), lines.size());
    }
    painter->setRenderHint(QPainter::Antialiasing, aaWasOn);
}

void FlowScene::drawForeground(QPainter *painter, const QRectF &rect)
{
    QGraphicsScene::drawForeground(painter, rect);
    if (!nodes().isEmpty())
        return;
    painter->save();
    painter->setPen(QColor(0xc8, 0xc8, 0xce));
    QFont font = painter->font();
    font.setPixelSize(16);
    painter->setFont(font);
    const QRectF hintRect = rect.adjusted(24, 24, -24, -24);
    painter->drawText(hintRect, Qt::AlignCenter,
                      QStringLiteral("从左侧工具箱拖入或双击算子，开始搭建流程"));
    painter->restore();
}

NodeBase *FlowScene::createNode(NodeBase::NodeType type, const QPointF &pos, const QString &nodeName)
{
    recordUndo();
    NodeBase *node = NodeFactory::createNode(this, type, nodeName);

    if (node) {
        node->setProperty("vfpNodeUid", vfp::domain::makeNodeUid());
        node->setPosition(pos);
        node->setFlowSceneRef(this);
        node->init();
        
        // Create graphics item
        NodeGraphicsItem *item = new NodeGraphicsItem(node);
        item->setPos(pos);
        this->addItem(item);
        
        // Update ports to ensure they have correct positions
        item->updatePorts();
        
        {
            QMutexLocker locker(&m_graphMutex);
            m_nodeItems[node] = item;
        }
        emit nodeAdded(node);
        emit nodeGraphicsItemCreated(item);
    }
    
    return node;
}

NodeBase *FlowScene::createNodeByTypeIdOrName(const QString &typeId, int typeValue,
                                              const QString &name)
{
    NodeBase *node = nullptr;
    if (!typeId.isEmpty())
        node = NodeRegistry::instance().createById(typeId, this);
    if (!node && typeValue >= 0)
        node = NodeFactory::createNode(this, static_cast<NodeBase::NodeType>(typeValue), name);
    if (!node)
        return nullptr;
    // 端口在这里建（见各算子的 init()）。历史上 duplicateNode / createNodeFromTemplate 都漏了这一步，
    // 于是"复制/模板插入出来的算子没有端口、连不上线"——流程还照样能跑，极难发现。
    node->init();
    return node;
}

NodeBase *FlowScene::duplicateNode(NodeBase *node)
{
    if (!node || isEditLocked()) return nullptr;
    recordUndo();

    // 序列化原算子参数（moduleId 不复制，副本保持自己的模块 ID）
    QJsonObject json = node->toJson();
    json.remove(QStringLiteral("moduleId"));
    json.remove(QStringLiteral("position"));

    // 优先按注册表 ID 克隆（保留具体算子类型），否则按名称回退。
    // 走统一入口：它负责 init()（建端口）——旧实现直接用 createById，副本没有端口、连不上线。
    NodeBase *clone = createNodeByTypeIdOrName(node->property("vfpNodeTypeId").toString(),
                                               int(node->type()), node->name());
    if (!clone) return nullptr;

    clone->fromJson(json);
    if (node->name().contains(QStringLiteral("_副本"))) {
        clone->setName(node->name() + QStringLiteral("2"));
    } else {
        clone->setName(node->name() + QStringLiteral("_副本"));
    }
    clone->setEnabled(node->isEnabled());

    adoptNode(clone, node->position() + QPointF(30, 30));
    return clone;
}

void FlowScene::adoptNode(NodeBase *node, const QPointF &pos)
{
    if (!node) return;
    if (node->property("vfpNodeUid").toString().isEmpty())
        node->setProperty("vfpNodeUid", vfp::domain::makeNodeUid());
    // 与 createNode 同口径：归属必须绑定，否则载入/复制出的节点 flowSceneRef() 为空，
    // 订阅下拉、变量引用菜单、ROI 撤销与运行期场景夹具都会静默失效。
    node->setFlowSceneRef(this);
    node->setPosition(pos);

    // 创建图形项并加入场景
    NodeGraphicsItem *item = new NodeGraphicsItem(node);
    item->setPos(pos);
    this->addItem(item);
    item->updatePorts();

    {
        QMutexLocker locker(&m_graphMutex);
        m_nodeItems[node] = item;
    }
    emit nodeAdded(node);
    emit nodeGraphicsItemCreated(item);
}

NodeBase *FlowScene::createNodeFromTemplate(const QString &templateName, const QPointF &pos)
{
    if (isEditLocked()) return nullptr;

    NodeTemplateStore &store = NodeTemplateStore::instance();
    const QJsonObject nodeJson = store.nodeJson(templateName);
    if (nodeJson.isEmpty()) return nullptr;

    recordUndo();

    // 优先按注册表 ID 克隆（保留具体算子类型），否则按类型枚举 + 名称回退
    // ——与 duplicateNode 完全同一条路径（含 init() 建端口），模板因此对新增算子自动可用。
    NodeBase *node = createNodeByTypeIdOrName(store.typeIdOf(templateName),
                                              store.typeValueOf(templateName),
                                              store.nodeNameOf(templateName));
    if (!node) return nullptr;

    node->fromJson(nodeJson);

    // 重名就加后缀：变量引用按算子名定位，撞名会让"引用指向哪个算子"变得不确定。
    // 与片段插入共用 makeUniqueNodeName（单一实现，避免两处规则漂移）。
    const QString base = node->name().isEmpty() ? templateName : node->name();
    const QString unique = makeUniqueNodeName(base, node);
    if (!unique.isEmpty() && unique != node->name())
        node->setName(unique);

    adoptNode(node, pos);
    return node;
}

void FlowScene::removeNode(NodeBase *node)
{
    if (!node) {
        return;
    }

    recordUndo();          // 批量记录一次（内部连线删除由 m_undoBatch 抑制）
    ++m_undoBatch;

    // 分组维护：算子没了就不能再留在分组里；成员删光的分组自动解散（否则留下一个空框）。
    // 这里**不**记录撤销：外层已记录（或已批量抑制），见 deleteGroupItem 注释。
    const int removedModuleId = node->moduleId();
    for (NodeGroupItem *g : QList<NodeGroupItem *>(m_groups)) {
        if (g && g->removeMember(removedModuleId) && g->isEmpty())
            deleteGroupItem(g);
    }

    // Remove all connections
    for (Port *port : node->inputPorts()) {
        for (MyProject::Connection *conn : port->connections()) {
            removeConnection(conn);
        }
    }
    for (Port *port : node->outputPorts()) {
        for (MyProject::Connection *conn : port->connections()) {
            removeConnection(conn);
        }
    }
    
    // 摘除成员集并判定是否走墓碑：有存活快照（执行线程正持有裸指针）时只摘除、延迟析构（S1）
    NodeGraphicsItem *item = nullptr;
    bool deferred = false;
    bool cameraTasksBusy = false;
    {
        QMutexLocker locker(&m_graphMutex);
        item = m_nodeItems.value(node, nullptr);
        m_nodeItems.remove(node);
        // AH7g：相机后台任务（枚举/开关/应用参数/取图）持有本节点裸指针，
        // closeCamera 的排空等待有 3s 超时，超时后仍可能有任务在途；此时不能 delete 节点。
        cameraTasksBusy =
            qobject_cast<MvsImageSourceNode *>(node) && CameraTaskLedger::inFlight() > 0;
        deferred = (m_liveSnapshotCount > 0) || cameraTasksBusy;
        if (deferred) {
            // AH8f：仅相机任务在飞时脱离 QObject 父子链，否则 ~FlowScene 的 ~QObject
            // 会递归删掉仍被 QThreadPool 任务使用的节点，墓碑机制被整条绕开（P0）。
            // 纯快照存活的墓碑仍由 ~QObject 回收（node_state_body 的所有权契约）。
            if (cameraTasksBusy)
                node->setParent(nullptr);
            m_retiredNodes.append(node);
        }
    }
    if (item) {
        removeItem(item);
        delete item;
    }

    emit nodeRemoved(node);
    if (!deferred) {
        delete node;
    } else if (cameraTasksBusy) {
        // 相机任务结束没有信号可等，轮询重试；在飞数为零后 flushRetired 才真正 delete。
        QTimer::singleShot(200, this, &FlowScene::flushRetired);
    }
    --m_undoBatch;
}

MyProject::Connection *FlowScene::createConnection(Port *source, Port *target, bool relaxedSemantics)
{
    if (!source || !target) {
        return nullptr;
    }

    QString reject;
    const bool semanticOk =
        PortConnectivity::canConnectPorts(source, target, &reject, !relaxedSemantics);
    if (!semanticOk) {
        if (!relaxedSemantics)
            emit connectionRejected(reject.isEmpty() ? QStringLiteral("(connection rejected)") : reject);
        return nullptr;
    }

    // FR2.5：禁止创建闭环连接。创建期即拦截，避免用户画出环后直到运行才报错。
    if (reachesNodeByOutgoingEdges(target->node(), source->node())) {
        if (relaxedSemantics) {
            // 放宽语义仅用于方案加载：历史文件中的闭环连线直接跳过，保留其余流程可用
            VFP_DEBUG << "跳过形成环路的连线（方案文件中存在闭环）";
        } else {
            emit connectionRejected(QStringLiteral("禁止创建闭环连接：该连线会使流程形成环路"));
        }
        return nullptr;
    }

    // 语义/闭环校验都过了才记撤销（2026-10-25 复核 P3-11）：原来 recordUndo 在校验之前，
    // 于是一次被拒的连线也会往撤销栈压一步快照并清空 redo 栈——现场表现是"线没连上，
    // 但按一次 Ctrl+Z 却撤掉了别的东西 / 重做莫名其妙没了"。
    recordUndo();

    // Create connection
    MyProject::Connection *connection = new MyProject::Connection(source, target, this);
    connection->setProperty("vfpEdgeUid", vfp::domain::makeEdgeUid());
    
    // Create graphics item
    ConnectionGraphicsItem *item = new ConnectionGraphicsItem(connection, nullptr);
    addItem(item);
    
    {
        QMutexLocker locker(&m_graphMutex);
        m_connectionItems[connection] = item;
    }
    
    // Update connection path to ensure it's displayed correctly
    item->updatePath();
    
    emit connectionAdded(connection);
    
    return connection;
}

void FlowScene::removeConnection(MyProject::Connection *connection)
{
    if (!connection) {
        return;
    }
    
    if (m_undoBatch <= 0) {
        recordUndo();   // 独立删除连线时记录（批量删除由 removeNode 统一记录）
    }
    
    // 摘除成员集并判定是否走墓碑（与 removeNode 同款，S1）
    ConnectionGraphicsItem *item = nullptr;
    bool deferred = false;
    {
        QMutexLocker locker(&m_graphMutex);
        item = m_connectionItems.value(connection, nullptr);
        m_connectionItems.remove(connection);
        deferred = (m_liveSnapshotCount > 0);
        if (deferred) {
            m_retiredConnections.append(connection);
        }
    }
    if (item) {
        removeItem(item);
        delete item;
    }

    // 先 emit 再 delete：槽函数收到的指针必须仍然有效
    // （原实现先 delete 后 emit，信号携带的是悬垂指针；墓碑路径下对象必然有效）
    emit connectionRemoved(connection);
    if (!deferred) {
        delete connection;
    }
}

// ---- 撤销/重做（快照式） ----

void FlowScene::recordUndo()
{
    if (m_restoring || isEditLocked() || m_undoBatch > 0) {
        return;
    }
    ProjectManager pm;
    m_undoStack.append(pm.sceneToJson(this));
    if (m_undoStack.size() > kUndoLimit) {
        m_undoStack.removeFirst();
    }
    m_redoStack.clear();
    emit undoAvailable(true);
    emit redoAvailable(false);
}

QJsonObject FlowScene::currentSceneSnapshot() const
{
    ProjectManager pm;
    return pm.sceneToJson(const_cast<FlowScene *>(this));
}

void FlowScene::pushUndoSnapshot(const QJsonObject &snapshot)
{
    if (m_restoring || isEditLocked() || m_undoBatch > 0 || snapshot.isEmpty())
        return;
    m_undoStack.append(snapshot);
    if (m_undoStack.size() > kUndoLimit)
        m_undoStack.removeFirst();
    m_redoStack.clear();
    emit undoAvailable(true);
    emit redoAvailable(false);
}

void FlowScene::dropLastUndoSnapshot()
{
    if (m_undoStack.isEmpty())
        return;
    m_undoStack.removeLast();
    emit undoAvailable(!m_undoStack.isEmpty());
}

void FlowScene::clearUndoHistory()
{
    // 恢复快照时不清：restoreSnapshot → sceneFromJson 走的是同一条路，而 undo() 正是
    // 先把当前状态压进 m_redoStack 再恢复——这里若清栈，redo 立刻失效（2026-10-25
    // 由 UndoHistoryAfterLoadTest 第二腿实测抓到）。载入路径 m_restoring 为 false，照常清。
    if (m_restoring)
        return;
    {
        QMutexLocker locker(&m_graphMutex);
        m_undoStack.clear();
        m_redoStack.clear();
    }
    // 信号在锁外发（与 recordUndo/undo/redo 同一纪律）
    emit undoAvailable(false);
    emit redoAvailable(false);
}

void FlowScene::beginUndoBatch()
{
    ++m_undoBatch;
}

void FlowScene::endUndoBatch()
{
    if (m_undoBatch > 0)
        --m_undoBatch;
}

void FlowScene::restoreSnapshot(const QJsonObject &snapshot)
{
    m_restoring = true;
    clearScene();
    ProjectManager pm;
    pm.sceneFromJson(snapshot, this);
    m_restoring = false;
}

bool FlowScene::undo()
{
    if (m_undoStack.isEmpty() || isEditLocked()) {
        return false;
    }
    ProjectManager pm;
    m_redoStack.append(pm.sceneToJson(this));
    if (m_redoStack.size() > kUndoLimit) {
        m_redoStack.removeFirst();
    }
    const QJsonObject snapshot = m_undoStack.takeLast();
    restoreSnapshot(snapshot);
    emit undoAvailable(!m_undoStack.isEmpty());
    emit redoAvailable(true);
    return true;
}

bool FlowScene::redo()
{
    if (m_redoStack.isEmpty() || isEditLocked()) {
        return false;
    }
    ProjectManager pm;
    m_undoStack.append(pm.sceneToJson(this));
    if (m_undoStack.size() > kUndoLimit) {
        m_undoStack.removeFirst();
    }
    const QJsonObject snapshot = m_redoStack.takeLast();
    restoreSnapshot(snapshot);
    emit undoAvailable(true);
    emit redoAvailable(!m_redoStack.isEmpty());
    return true;
}

QStringList FlowScene::undoHistoryTexts() const
{
    // 栈尾是"下一步要撤销到的状态"；历史菜单按最新在前展示。
    QStringList texts;
    texts.reserve(m_undoStack.size());
    for (int i = m_undoStack.size() - 1; i >= 0; --i) {
        const QJsonObject &snapshot = m_undoStack.at(i);
        const int nodes = snapshot.value(QStringLiteral("nodes")).toArray().size();
        const int connections = snapshot.value(QStringLiteral("connections")).toArray().size();
        texts << tr("返回到 %1 个模块 / %2 条连线").arg(nodes).arg(connections);
    }
    return texts;
}

QStringList FlowScene::redoHistoryTexts() const
{
    QStringList texts;
    texts.reserve(m_redoStack.size());
    for (int i = m_redoStack.size() - 1; i >= 0; --i) {
        const QJsonObject &snapshot = m_redoStack.at(i);
        const int nodes = snapshot.value(QStringLiteral("nodes")).toArray().size();
        const int connections = snapshot.value(QStringLiteral("connections")).toArray().size();
        texts << tr("前进到 %1 个模块 / %2 条连线").arg(nodes).arg(connections);
    }
    return texts;
}


QList<NodeBase *> FlowScene::nodes() const
{
    QMutexLocker locker(&m_graphMutex);
    return m_nodeItems.keys();
}

QList<MyProject::Connection *> FlowScene::connections() const
{
    QMutexLocker locker(&m_graphMutex);
    return m_connectionItems.keys();
}

NodeGraphicsItem *FlowScene::getGraphicsItemForNode(NodeBase *node) const
{
    QMutexLocker locker(&m_graphMutex);
    return m_nodeItems.value(node, nullptr);
}

ConnectionGraphicsItem *FlowScene::getGraphicsItemForConnection(MyProject::Connection *connection) const
{
    QMutexLocker locker(&m_graphMutex);
    return m_connectionItems.value(connection, nullptr);
}

FlowScene::GraphSnapshotGuard FlowScene::captureGraphSnapshot()
{
    GraphSnapshot snap;
    {
        QMutexLocker locker(&m_graphMutex);
        snap.nodes = m_nodeItems.keys();
        snap.connections = m_connectionItems.keys();
        // 切片 C 立项书 P2 期段一：身份体与参数内核随快照入列（与 nodes 逐位对齐）。
        // shared_ptr 拷贝＝纯原子加，在图锁内进行是安全的——不跑用户代码、无死锁面；
        // 减（可能真析构状态体/内核）不得在任何其他锁的临界区内（§13.2 补充行）。
        for (NodeBase *n : snap.nodes) {
            snap.nodeStates.append(n->stateBody());
            snap.paramCores.append(n->paramCore());
        }
        ++m_liveSnapshotCount;
    }
    return GraphSnapshotGuard(this, std::move(snap));
}

void FlowScene::GraphSnapshotGuard::releaseHeld()
{
    if (m_scene.isNull()) {
        return;   // 场景已析构：无事可做（N-2，避免对已亡场景回调）
    }
    if (auto *scene = qobject_cast<FlowScene *>(m_scene.data())) {
        scene->releaseGraphSnapshot();
    }
    m_scene = nullptr;
}

void FlowScene::releaseGraphSnapshot()
{
    bool flushNow = false;
    {
        QMutexLocker locker(&m_graphMutex);
        if (m_liveSnapshotCount > 0) {
            --m_liveSnapshotCount;
        }
        flushNow = (m_liveSnapshotCount == 0);
    }
    if (!flushNow) {
        return;
    }
    // 墓碑析构必须在场景线程执行：节点可能挂着 QTimer/QObject 子对象，跨线程析构不安全。
    // 执行器线程释放快照时改为投递到场景线程（UI）执行。
    if (QThread::currentThread() == thread()) {
        flushRetired();
    } else {
        QMetaObject::invokeMethod(this, [this]() { flushRetired(); }, Qt::QueuedConnection);
    }
}

void FlowScene::flushRetired()
{
    {
        QMutexLocker locker(&m_graphMutex);
        if (m_liveSnapshotCount > 0) {
            return;   // 仍有存活快照：本轮不析构，等最后一次释放再 flush
        }
        // AH7g：相机后台任务可能在 closeCamera 3s 超时后仍在途，墓碑继续留着。
        if (CameraTaskLedger::inFlight() > 0) {
            QTimer::singleShot(200, this, &FlowScene::flushRetired);
            return;
        }
    }
    QList<NodeBase *> nodes;
    QList<MyProject::Connection *> conns;
    {
        QMutexLocker locker(&m_graphMutex);
        nodes.swap(m_retiredNodes);
        conns.swap(m_retiredConnections);
    }
    // 先删连边再删节点：连边持有两端端口指针，先释放更安全
    for (MyProject::Connection *c : conns) {
        delete c;
    }
    for (NodeBase *n : nodes) {
        delete n;
    }
}

void FlowScene::clearScene()
{
    clearDropPreview();
    // 用加锁读取的副本驱动删除（remove* 内部各自持锁；有存活快照时自动走墓碑延迟析构）
    for (MyProject::Connection *conn : connections()) {
        removeConnection(conn);
    }
    for (NodeBase *node : nodes()) {
        removeNode(node);
    }
    for (CommentGraphicsItem *c : m_comments) {
        if (c) {
            removeItem(c);
            delete c;
        }
    }
    m_comments.clear();
    // 分组框同样必须显式清理：QGraphicsScene::clear() 是禁用的（见头文件），
    // 而上面逐个 removeNode 时成员删光的分组已自动解散，这里收尾剩下的。
    for (NodeGroupItem *g : m_groups) {
        if (g) {
            removeItem(g);
            delete g;
        }
    }
    m_groups.clear();
    {
        QMutexLocker locker(&m_graphMutex);
        m_nodeItems.clear();
        m_connectionItems.clear();
    }
    // 兜底：无存活快照时把墓碑一并析构。否则 clearScene（含 ~FlowScene 路径）会把这些
    // 已摘除待删的对象漏掉，造成析构期泄漏。flushRetired() 内部自会检查存活句柄。
    flushRetired();
}

void FlowScene::setEditLocked(bool locked)
{
    m_editLocked = locked;
    // 锁定/解锁所有节点图形的可移动性（加锁取副本再改，避免与执行线程读成员集并发）
    // 有效锁 = 运行态锁 ∨ 用户显式锁：只关运行态锁时，用户锁仍须生效。
    const bool effective = m_editLocked || m_userLocked;
    QList<NodeGraphicsItem *> items;
    {
        QMutexLocker locker(&m_graphMutex);
        items = m_nodeItems.values();
    }
    for (NodeGraphicsItem *item : items) {
        item->setFlag(QGraphicsItem::ItemIsMovable, !effective);
    }
    for (CommentGraphicsItem *c : m_comments) {
        if (c)
            c->setFlag(QGraphicsItem::ItemIsMovable, !effective);
    }
    for (NodeGroupItem *g : m_groups) {
        if (g)
            g->setFlag(QGraphicsItem::ItemIsMovable, !effective);
    }
}

void FlowScene::setUserLocked(bool locked)
{
    if (m_userLocked == locked)
        return;
    m_userLocked = locked;
    // 与运行态锁取或后统一施加（setEditLocked 内部会再算一次有效锁）。
    setEditLocked(m_editLocked);
}

bool FlowScene::isEditLocked() const
{
    return m_editLocked || m_userLocked;
}

void FlowScene::dragEnterEvent(QGraphicsSceneDragDropEvent *event)
{
    if (isEditLocked()) { clearDropPreview(); event->ignore(); return; }
    const QMimeData *mime = event->mimeData();
    if (!mime) return;
    NodeBase::NodeType type = NodeBase::IMAGE_ACQUISITION;
    QString nodeName;
    if (resolveToolDropMime(mime, type, nodeName)) {
        event->acceptProposedAction();
        updateDropPreview(mime, event->scenePos());
    } else {
        event->ignore();
        clearDropPreview();
    }
}

void FlowScene::dragMoveEvent(QGraphicsSceneDragDropEvent *event)
{
    if (isEditLocked()) { clearDropPreview(); event->ignore(); return; }
    const QMimeData *mime = event->mimeData();
    if (!mime) return;
    NodeBase::NodeType type = NodeBase::IMAGE_ACQUISITION;
    QString nodeName;
    if (resolveToolDropMime(mime, type, nodeName)) {
        event->acceptProposedAction();
        updateDropPreview(mime, event->scenePos());
    } else {
        event->ignore();
        clearDropPreview();
    }
}

void FlowScene::dragLeaveEvent(QGraphicsSceneDragDropEvent *event)
{
    clearDropPreview();
    QGraphicsScene::dragLeaveEvent(event);
}

void FlowScene::clearDropPreview()
{
    if (m_dropPreviewItem) {
        removeItem(m_dropPreviewItem);
        delete m_dropPreviewItem;
        m_dropPreviewItem = nullptr;
    }
    if (m_dropPreviewNode) {
        delete m_dropPreviewNode;
        m_dropPreviewNode = nullptr;
    }
    m_dropPreviewKey.clear();
}

void FlowScene::updateDropPreview(const QMimeData *mime, const QPointF &scenePos)
{
    if (isEditLocked() || !mime) {
        clearDropPreview();
        return;
    }
    NodeBase::NodeType type = NodeBase::IMAGE_ACQUISITION;
    QString nodeName;
    if (!resolveToolDropMime(mime, type, nodeName)) {
        clearDropPreview();
        return;
    }

    const QString key = QStringLiteral("%1|%2").arg(static_cast<int>(type)).arg(nodeName);
    if (key != m_dropPreviewKey || !m_dropPreviewNode) {
        if (m_dropPreviewNode) {
            delete m_dropPreviewNode;
            m_dropPreviewNode = nullptr;
        }
        m_dropPreviewNode = NodeFactory::createNode(nullptr, type, nodeName);
        if (m_dropPreviewNode)
            m_dropPreviewNode->init();
        m_dropPreviewKey = key;
    }
    if (!m_dropPreviewNode) {
        clearDropPreview();
        return;
    }

    QSizeF nodeSize = m_dropPreviewNode->size();
    if (!nodeSize.isValid() || nodeSize.isEmpty())
        nodeSize = QSizeF(FlowCanvasStyle::kNodeWidth, FlowCanvasStyle::kNodeHeight);
    QRectF newRect(scenePos, nodeSize);
    DropAutoConnect pick = findDropAutoConnect(newRect, m_dropPreviewNode);
    if (pick.neighbor) {
        // 磁吸对齐：与邻近节点中心对齐（横向串联对齐 Y / 竖向串联对齐 X），松手落点同口径
        const QRectF nb = pick.neighbor->sceneBoundingRect();
        QRectF aligned = newRect;
        if (pick.horizontalLayout)
            aligned.moveTop(nb.center().y() - newRect.height() * 0.5);
        else
            aligned.moveLeft(nb.center().x() - newRect.width() * 0.5);
        if (aligned.topLeft() != newRect.topLeft()) {
            newRect = aligned;
            pick = findDropAutoConnect(newRect, m_dropPreviewNode);
        }
    }

    const bool hasEdge = pick.hasEdge();
    const bool showGuide = pick.neighbor != nullptr;
    QLineF guide;
    if (showGuide) {
        const QRectF nb = pick.neighbor->sceneBoundingRect();
        if (pick.horizontalLayout) {
            const qreal y = nb.center().y();
            guide = QLineF(qMin(nb.left(), newRect.left()) - 16.0, y,
                           qMax(nb.right(), newRect.right()) + 16.0, y);
        } else {
            const qreal x = nb.center().x();
            guide = QLineF(x, qMin(nb.top(), newRect.top()) - 16.0,
                           x, qMax(nb.bottom(), newRect.bottom()) + 16.0);
        }
    }

    if (!m_dropPreviewItem) {
        m_dropPreviewItem = new FlowDropPreviewItem();
        addItem(m_dropPreviewItem);
    }
    static_cast<FlowDropPreviewItem *>(m_dropPreviewItem)
        ->setPreview(newRect, nodeName, static_cast<int>(type), hasEdge,
                     hasEdge ? pick.srcPos : QPointF(),
                     hasEdge ? pick.dstPos : QPointF(),
                     showGuide, guide);
}

FlowScene::DropAutoConnect FlowScene::findDropAutoConnect(const QRectF &nr,
                                                          NodeBase *newNode) const
{
    DropAutoConnect result;
    if (!newNode)
        return result;

    // 对齐判据：水平串联要求竖直中心差 ≤ 20px 且左边缘距已有模块右边缘 0~64px；
    // 竖直串联要求水平中心差 ≤ 20px 且上边缘距已有模块下边缘 0~64px。
    QList<NodeGraphicsItem *> existing;
    {
        QMutexLocker locker(&m_graphMutex);
        existing = m_nodeItems.values();
    }
    NodeGraphicsItem *bestItem = nullptr;
    qreal bestGap = 64.0;
    bool sourceIsExisting = true;
    bool horizontalLayout = true;
    for (NodeGraphicsItem *item : existing) {
        if (!item || item == nullptr || item->node() == newNode)
            continue;
        const QRectF er = item->sceneBoundingRect();
        // 被别的卡片压住的邻居不参与自动连线：否则连线会接到看不见的节点（U2-12）。
        const auto coveredByOtherNode = [this, newNode, item](const QPointF &pt) {
            const QList<QGraphicsItem *> hits = items(pt);
            for (QGraphicsItem *hit : hits) {
                NodeGraphicsItem *owner = nullptr;
                for (QGraphicsItem *p = hit; p; p = p->parentItem()) {
                    if (auto *ni = dynamic_cast<NodeGraphicsItem *>(p)) {
                        owner = ni;
                        break;
                    }
                }
                if (!owner)
                    continue;
                if (owner == item)
                    return false;
                if (owner->node() == newNode)
                    continue;
                return true;
            }
            return false;
        };
        // 新建在已有右侧：已有 → 新建
        const qreal hGap = nr.left() - er.right();
        if (qAbs(er.center().y() - nr.center().y()) <= 20.0
            && hGap >= -8.0 && hGap <= 64.0 && hGap < bestGap
            && !coveredByOtherNode(QPointF(er.right() - 2.0, er.center().y()))) {
            bestItem = item;
            bestGap = hGap;
            sourceIsExisting = true;
            horizontalLayout = true;
        }
        // 新建在已有左侧：新建 → 已有
        const qreal hGapLeft = er.left() - nr.right();
        if (qAbs(er.center().y() - nr.center().y()) <= 20.0
            && hGapLeft >= -8.0 && hGapLeft <= 64.0 && hGapLeft < bestGap
            && !coveredByOtherNode(QPointF(er.left() + 2.0, er.center().y()))) {
            bestItem = item;
            bestGap = hGapLeft;
            sourceIsExisting = false;
            horizontalLayout = true;
        }
        // 新建在已有下方：已有 → 新建
        const qreal vGap = nr.top() - er.bottom();
        if (qAbs(er.center().x() - nr.center().x()) <= 20.0
            && vGap >= -8.0 && vGap <= 64.0 && vGap < bestGap
            && !coveredByOtherNode(QPointF(er.center().x(), er.bottom() - 2.0))) {
            bestItem = item;
            bestGap = vGap;
            sourceIsExisting = true;
            horizontalLayout = false;
        }
        // 新建在已有上方：新建 → 已有
        const qreal vGapTop = er.top() - nr.bottom();
        if (qAbs(er.center().x() - nr.center().x()) <= 20.0
            && vGapTop >= -8.0 && vGapTop <= 64.0 && vGapTop < bestGap
            && !coveredByOtherNode(QPointF(er.center().x(), er.top() + 2.0))) {
            bestItem = item;
            bestGap = vGapTop;
            sourceIsExisting = false;
            horizontalLayout = false;
        }
    }
    if (!bestItem)
        return result;

    result.neighbor = bestItem;
    result.horizontalLayout = horizontalLayout;
    NodeBase *srcNode = sourceIsExisting ? bestItem->node() : newNode;
    NodeBase *dstNode = sourceIsExisting ? newNode : bestItem->node();
    if (!srcNode || !dstNode)
        return result;
    for (Port *out : srcNode->outputPorts()) {
        for (Port *in : dstNode->inputPorts()) {
            const PortDataType a = out->dataType();
            const PortDataType b = in->dataType();
            if (a == b || a == PortDataType::Any || a == PortDataType::Unknown
                || b == PortDataType::Any || b == PortDataType::Unknown) {
                result.srcPort = out;
                result.dstPort = in;
                break;
            }
        }
        if (result.srcPort)
            break;
    }
    if (!result.srcPort || !result.dstPort)
        return result;

    // 端口场景坐标：已有节点优先用真实 PortGraphicsItem；预览节点按节点矩形与端口序号计算
    auto portScenePos = [this](NodeBase *node, Port *port, const QRectF &fallback) -> QPointF {
        NodeGraphicsItem *item = getGraphicsItemForNode(node);
        const QRectF r = item ? item->sceneBoundingRect() : fallback;
        if (item) {
            if (PortGraphicsItem *pi = item->getPortGraphicsItem(port))
                return pi->scenePos();
        }
        if (port->type() == Port::INPUT) {
            const QList<Port *> ins = node->inputPorts();
            const int idx = ins.indexOf(port);
            return QPointF(r.left(), r.top() + (idx + 1) * r.height() / (ins.size() + 1));
        }
        const QList<Port *> outs = node->outputPorts();
        const int idx = outs.indexOf(port);
        return QPointF(r.right(), r.top() + (idx + 1) * r.height() / (outs.size() + 1));
    };
    result.srcPos = portScenePos(srcNode, result.srcPort, nr);
    result.dstPos = portScenePos(dstNode, result.dstPort, nr);
    return result;
}

void FlowScene::dropEvent(QGraphicsSceneDragDropEvent *event)
{
    if (isEditLocked()) { clearDropPreview(); event->ignore(); return; }
    const QMimeData *mime = event->mimeData();
    if (!mime) { clearDropPreview(); QGraphicsScene::dropEvent(event); return; }

    NodeBase::NodeType type = NodeBase::IMAGE_ACQUISITION;
    QString nodeName;
    if (!resolveToolDropMime(mime, type, nodeName)) {
        clearDropPreview();
        QGraphicsScene::dropEvent(event);
        return;
    }
    clearDropPreview();

    NodeBase *added = createNode(type, event->scenePos(), nodeName);
    if (added) {
        // 拖入后立即选中新节点：与粘贴路径一致，用户不必再点一次才能改参数（P2）
        clearSelection();
        if (NodeGraphicsItem *newItem = getGraphicsItemForNode(added))
            newItem->setSelected(true);
        emit nodeSelected(added);
        // 自动连线与落点预览共用 findDropAutoConnect：先在预览中看到磁吸对齐后的连线和辅助线，
        // 松手后节点落在同一对齐位置并建立同一对端口连线；连线不额外记撤销（与创建节点合并为一步）。
        NodeGraphicsItem *addedItem = getGraphicsItemForNode(added);
        if (addedItem) {
            const QRectF rawRect = addedItem->sceneBoundingRect();
            DropAutoConnect pick = findDropAutoConnect(rawRect, added);
            if (pick.neighbor) {
                const QRectF nb = pick.neighbor->sceneBoundingRect();
                QRectF aligned = rawRect;
                if (pick.horizontalLayout)
                    aligned.moveTop(nb.center().y() - rawRect.height() * 0.5);
                else
                    aligned.moveLeft(nb.center().x() - rawRect.width() * 0.5);
                if (aligned.topLeft() != rawRect.topLeft()) {
                    added->setPosition(aligned.topLeft());
                    addedItem->setPos(aligned.topLeft());
                    addedItem->syncNodeGeometry();
                    pick = findDropAutoConnect(addedItem->sceneBoundingRect(), added);
                }
            }
            if (pick.srcPort && pick.dstPort) {
                beginUndoBatch();
                createConnection(pick.srcPort, pick.dstPort);
                endUndoBatch();
            }
        }
    }
    event->acceptProposedAction();
}

void FlowScene::mousePressEvent(QGraphicsSceneMouseEvent *event)
{
    QGraphicsScene::mousePressEvent(event);
    NodeBase *sel = nullptr;
    for (QGraphicsItem *it : selectedItems()) {
        if (auto *n = dynamic_cast<NodeGraphicsItem *>(it)) {
            n->m_selected = true;
            if (!sel)
                sel = n->node();
        }
    }
    QList<NodeGraphicsItem *> nodeItems;
    {
        QMutexLocker locker(&m_graphMutex);
        nodeItems = m_nodeItems.values();
    }
    for (NodeGraphicsItem *n : nodeItems) {
        n->m_selected = n->isSelected();
        n->update();
    }
    emit nodeSelected(sel);
}

void FlowScene::keyPressEvent(QKeyEvent *event)
{
    if (!isEditLocked() && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)) {
        deleteSelectedItems();
        event->accept();
        return;
    }
    // 画布聚焦时的 Ctrl+C / Ctrl+V：转成请求交给窗口（粘贴位置要用视图中心），
    // 这样参数框/日志里的 Ctrl+C 仍是原生文本复制（那些控件不经过本场景）。
    if (event->matches(QKeySequence::Copy)) {
        emit copySelectionRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Paste)) {
        emit pasteRequested();
        event->accept();
        return;
    }
    QGraphicsScene::keyPressEvent(event);
}

void FlowScene::contextMenuEvent(QGraphicsSceneContextMenuEvent *event)
{
    QGraphicsItem *hit = itemAt(event->scenePos(), QTransform());
    if (hit) {
        QGraphicsScene::contextMenuEvent(event);
        return;
    }
    QMenu menu;
    QAction *addCommentAct = menu.addAction(QStringLiteral("添加注释"));
    addCommentAct->setEnabled(!isEditLocked());
    // FR1.9：把选中的算子框成一组（纯视觉容器，不影响执行）
    const int selCount = selectedNodes().size();
    QAction *groupAct = menu.addAction(selCount >= 2
                                           ? QStringLiteral("创建分组（%1 个算子）").arg(selCount)
                                           : QStringLiteral("创建分组（请先选中 ≥2 个算子）"));
    groupAct->setEnabled(!isEditLocked() && selCount >= 2);
    QAction *chosen = menu.exec(event->screenPos());
    if (chosen == addCommentAct && !isEditLocked())
        addComment(event->scenePos(), QStringLiteral("注释"));
    else if (chosen == groupAct && !isEditLocked())
        createGroupFromSelection();
}

QList<NodeBase *> FlowScene::selectedNodes() const
{
    QList<NodeBase *> out;
    for (QGraphicsItem *it : selectedItems()) {
        if (auto *n = dynamic_cast<NodeGraphicsItem *>(it))
            out.append(n->node());
    }
    return out;
}

void FlowScene::deleteSelectedItems()
{
    if (isEditLocked())
        return;
    const auto nodes = selectedNodes();
    QList<CommentGraphicsItem *> comments;
    QList<NodeGroupItem *> groups;
    QList<MyConnection *> connections;
    for (QGraphicsItem *it : selectedItems()) {
        if (auto *c = dynamic_cast<CommentGraphicsItem *>(it))
            comments.append(c);
        else if (auto *g = dynamic_cast<NodeGroupItem *>(it))
            groups.append(g);
        else if (auto *cn = dynamic_cast<ConnectionGraphicsItem *>(it)) {
            if (cn->connection())
                connections.append(cn->connection());   // Delete 也能删连线（此前只能右键）
        }
    }
    if (nodes.isEmpty() && comments.isEmpty() && groups.isEmpty() && connections.isEmpty())
        return;
    recordUndo();
    ++m_undoBatch;
    // 先删连线再删节点：removeNode 会连带删掉与之相连的连线，避免重复删同一对象
    for (MyConnection *cn : connections)
        removeConnection(cn);
    for (NodeBase *n : nodes)
        removeNode(n);
    for (CommentGraphicsItem *c : comments)
        removeComment(c);
    // 选中分组按 Delete = 解散（只删框，组内算子保留）；上面删节点可能已把某个分组连带解散，
    // 故先确认它还在容器里再删（避免对已析构对象二次操作）。
    for (NodeGroupItem *g : groups) {
        if (m_groups.contains(g))
            deleteGroupItem(g);
    }
    --m_undoBatch;
}

void FlowScene::setSelectedNodesEnabled(bool on)
{
    if (isEditLocked())
        return;
    recordUndo();
    for (NodeBase *n : selectedNodes()) {
        if (n)
            n->setEnabled(on);
    }
    update();
}

CommentGraphicsItem *FlowScene::addComment(const QPointF &pos, const QString &text)
{
    if (!m_restoring)
        recordUndo();
    auto *item = new CommentGraphicsItem(text);
    item->setPos(pos);
    item->setFlag(QGraphicsItem::ItemIsMovable, !isEditLocked());
    addItem(item);
    m_comments.append(item);
    return item;
}

void FlowScene::removeComment(CommentGraphicsItem *item)
{
    if (!item)
        return;
    if (!m_restoring && m_undoBatch == 0)
        recordUndo();
    m_comments.removeAll(item);
    removeItem(item);
    delete item;
}

// ---- 算子分组（Group，FR1.9）----
// 分组是纯视觉容器：不参与执行（不发 nodeAdded / connection* 信号），只随方案与撤销快照持久化。

void FlowScene::refreshGroupVisibility()
{
    // 被任一折叠分组藏起来的成员（模块号集合）
    QSet<int> hiddenIds;
    for (NodeGroupItem *group : m_groups) {
        if (group && group->isCollapsed()) {
            for (int moduleId : group->memberIds())
                hiddenIds.insert(moduleId);
        }
    }

    for (NodeBase *node : nodes()) {
        if (!node)
            continue;
        NodeGraphicsItem *item = getGraphicsItemForNode(node);
        if (!item)
            continue;
        const bool visible = !hiddenIds.contains(node->moduleId());
        item->setVisible(visible);
        // 隐藏的算子必须取消选中：否则 Delete 会删掉"用户看不见的算子"
        if (!visible && item->isSelected())
            item->setSelected(false);
    }

    for (MyProject::Connection *conn : connections()) {
        if (!conn)
            continue;
        ConnectionGraphicsItem *item = getGraphicsItemForConnection(conn);
        if (!item)
            continue;
        Port *sourcePort = conn->sourcePort();
        Port *targetPort = conn->targetPort();
        const bool endHidden =
            (sourcePort && sourcePort->node() && hiddenIds.contains(sourcePort->node()->moduleId()))
            || (targetPort && targetPort->node()
                && hiddenIds.contains(targetPort->node()->moduleId()));
        // 连线只要有一端被藏起来就一起藏：否则会出现"悬空的线"，看着像坏了
        item->setVisible(!endHidden);
    }
    update();
}

void FlowScene::deleteGroupItem(NodeGroupItem *group)
{
    if (!group)
        return;
    // 注意：本函数**不记撤销**。记录时机由调用方掌握（结构变化前记 / 批量内只记一次），
    // 否则会把"改动之后"的状态塞进撤销栈，导致第一次撤销看起来没反应。
    m_groups.removeAll(group);
    // 关键安全点：分组没了，被它藏起来的成员必须重新可见——否则"解散分组"后算子凭空消失
    // （数据还在，但看不到也点不到，等同丢工作）。这里只清状态，可见性由末尾统一重算。
    if (group->isCollapsed())
        group->clearCollapsedForRemoval();
    removeItem(group);
    delete group;
    refreshGroupVisibility();
}

NodeGroupItem *FlowScene::createGroupFromSelection(const QString &title)
{
    if (isEditLocked())
        return nullptr;
    const QList<NodeBase *> sel = selectedNodes();
    if (sel.size() < 2)
        return nullptr;   // 单个算子的"分组"没有意义（框只会贴住它自己）

    recordUndo();   // 结构变化前记录（分组会进方案文件、也会被撤销快照带上）

    QList<int> ids;
    for (NodeBase *n : sel) {
        if (n)
            ids.append(n->moduleId());
    }

    auto *group = new NodeGroupItem(
        title.isEmpty() ? QStringLiteral("分组 %1").arg(m_groups.size() + 1) : title);
    group->setMembers(ids);
    addItem(group);
    group->fitToMembers();
    m_groups.append(group);
    update();
    return group;
}

void FlowScene::removeGroup(NodeGroupItem *group)
{
    if (!group)
        return;
    if (!m_restoring && m_undoBatch == 0)
        recordUndo();
    deleteGroupItem(group);
}

int FlowScene::dissolveSelectedGroups()
{
    if (isEditLocked())
        return 0;
    QList<NodeGroupItem *> selected;
    for (QGraphicsItem *it : selectedItems()) {
        if (auto *g = dynamic_cast<NodeGroupItem *>(it))
            selected.append(g);
    }
    if (selected.isEmpty())
        return 0;

    recordUndo();
    ++m_undoBatch;
    for (NodeGroupItem *g : selected)
        deleteGroupItem(g);
    --m_undoBatch;
    update();
    return selected.size();
}

NodeGroupItem *FlowScene::groupOfNode(NodeBase *node) const
{
    if (!node)
        return nullptr;
    const int id = node->moduleId();
    for (NodeGroupItem *g : m_groups) {
        if (g && g->hasMember(id))
            return g;
    }
    return nullptr;
}

QString FlowScene::makeUniqueNodeName(const QString &base, NodeBase *exclude) const
{
    const QString trimmed = base.trimmed();
    if (trimmed.isEmpty())
        return trimmed;

    // nodes() 内部持图锁取副本，避免与执行线程并发读写成员集
    const QList<NodeBase *> existing = nodes();
    QString candidate = trimmed;
    int suffix = 2;
    for (;;) {
        bool taken = false;
        for (NodeBase *other : existing) {
            if (other && other != exclude && other->name() == candidate) {
                taken = true;
                break;
            }
        }
        if (!taken)
            return candidate;
        candidate = trimmed + QStringLiteral("_%1").arg(suffix++);
    }
}

void FlowScene::registerLoadedGroup(NodeGroupItem *group, qreal width, qreal height)
{
    if (!group)
        return;
    group->setFlag(QGraphicsItem::ItemIsMovable, !isEditLocked());
    group->setFrameSize(width, height);
    addItem(group);
    m_groups.append(group);
    // 折叠状态随文件存过：挂进场景后立即生效（否则折叠的方案载入后成员全露出来）
    group->applyCollapsedState();
}

NodeBase *FlowScene::nodeByModuleId(int moduleId) const
{
    // nodes() 内部持图锁取副本，避免与执行线程并发读写成员集
    for (NodeBase *n : nodes()) {
        if (n && n->moduleId() == moduleId)
            return n;
    }
    return nullptr;
}

// ---- 运行期子流程（FR15.10，方案 B）----

bool FlowScene::defineSubFlowFromSelection(const QString &name, QString *error)
{
    auto fail = [error](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return fail(QStringLiteral("子流程名称不能为空"));

    QMutexLocker locker(&m_graphMutex);
    const QList<NodeBase *> sel = selectedNodes();
    if (sel.size() < 2)
        return fail(QStringLiteral("请先选中至少 2 个算子，再定义为子流程"));

    // 名称唯一
    for (const SubFlowDef &d : m_subFlows) {
        if (d.name == trimmed)
            return fail(QStringLiteral("子流程「%1」已存在").arg(trimmed));
    }
    // 成员不得已属于其它子流程（一个算子只属于一个定义，否则调度语义不明）
    for (const SubFlowDef &d : m_subFlows) {
        for (NodeBase *n : sel) {
            if (n && d.members.contains(n->moduleId()))
                return fail(QStringLiteral("算子「%1」已属于子流程「%2」").arg(n->fullName(), d.name));
        }
    }

    QSet<NodeBase *> memberSet(sel.cbegin(), sel.cend());
    const QList<MyProject::Connection *> conns = m_connectionItems.keys();

    // 边界校验：成员与成员之外的算子之间不允许连线（数据一律经调用点进出）
    for (MyProject::Connection *c : conns) {
        if (!c)
            continue;
        NodeBase *s = c->getSourceNode();
        NodeBase *t = c->getDestinationNode();
        if (!s || !t)
            continue;
        const bool sIn = memberSet.contains(s);
        const bool tIn = memberSet.contains(t);
        if (sIn != tIn) {
            return fail(QStringLiteral(
                            "子流程边界不允许连线：请先断开「%1」与成员之外的连线（数据经调用点进出）")
                            .arg((sIn ? s : t)->fullName()));
        }
    }

    // 入口 = 成员中唯一"无来自成员内部入边"的算子；出口 = 唯一"无去向成员内部出边"的算子
    NodeBase *input = nullptr;
    NodeBase *output = nullptr;
    int inCnt = 0, outCnt = 0;
    for (NodeBase *n : sel) {
        if (!n)
            continue;
        bool hasIn = false, hasOut = false;
        for (MyProject::Connection *c : conns) {
            if (!c)
                continue;
            if (c->getDestinationNode() == n && memberSet.contains(c->getSourceNode()))
                hasIn = true;
            if (c->getSourceNode() == n && memberSet.contains(c->getDestinationNode()))
                hasOut = true;
        }
        if (!hasIn) {
            input = n;
            ++inCnt;
        }
        if (!hasOut) {
            output = n;
            ++outCnt;
        }
    }
    if (inCnt != 1)
        return fail(QStringLiteral("子流程入口不唯一（找到 %1 个无内部输入的算子）：请把成员连成单进单出的链路")
                        .arg(inCnt));
    if (outCnt != 1)
        return fail(QStringLiteral("子流程出口不唯一（找到 %1 个无内部输出的算子）：请把成员连成单进单出的链路")
                        .arg(outCnt));

    recordUndo();
    SubFlowDef def;
    def.name = trimmed;
    for (NodeBase *n : sel) {
        if (n)
            def.members.append(n->moduleId());
    }
    def.input = input->moduleId();
    def.output = output->moduleId();
    m_subFlows.append(def);
    return true;
}

bool FlowScene::removeSubFlow(const QString &name)
{
    QMutexLocker locker(&m_graphMutex);
    for (int i = 0; i < m_subFlows.size(); ++i) {
        if (m_subFlows[i].name == name) {
            recordUndo();
            m_subFlows.removeAt(i);
            return true;
        }
    }
    return false;
}

QList<SubFlowDef> FlowScene::subFlows() const
{
    QMutexLocker locker(&m_graphMutex);
    return m_subFlows;
}

SubFlowDef FlowScene::subFlowByName(const QString &name) const
{
    QMutexLocker locker(&m_graphMutex);
    for (const SubFlowDef &d : m_subFlows) {
        if (d.name == name)
            return d;
    }
    return SubFlowDef();
}

void FlowScene::setFlowVariable(const QString &name, int type, const QVariant &value,
                               const QString &description)
{
    if (isEditLocked() || name.trimmed().isEmpty())
        return;
    FlowVariable v;
    v.name = name.trimmed();
    v.type = type;
    v.value = value;
    v.description = description;
    m_flowVariables[v.name] = v;
}

bool FlowScene::removeFlowVariable(const QString &name)
{
    if (isEditLocked())
        return false;
    return m_flowVariables.remove(name) > 0;
}

QVariant FlowScene::flowVariable(const QString &name) const
{
    return m_flowVariables.value(name).value;
}

void FlowScene::setFixture(const FlowFixture &fixture)
{
    // 名字闸与载入侧同口径（切片 B 夹具族首抽：闸收进夹具校验面）
    if (!FixtureValidation::isNameAccepted(fixture.name))
        return;
    m_fixtures[fixture.name.trimmed()] = fixture;
}

void FlowScene::setFixtureHomography(const QString &name, const QVector<double> &hom)
{
    // R-5：过去是 `size() < 6` 才拒、其余一律 `hom.mid(0, 6)` 存下 ⇒ 9 元 OpenCV 内参进来会被
    // **静默截断**成 fx/fy/cx/cy/k1/k2 当仿射用（void 返回、不留痕）。夹具矩阵槽位只接受恰好 6 项；
    // 不合要求的载荷一律不写，夹具保持"没有矩阵"，下游读侧按既有形态判红并报出实际项数。
    // 两道闸（名字与项数）与载入侧同口径（收在夹具校验面，切片 B 夹具族首抽）
    if (!FixtureValidation::isNameAccepted(name)
        || !FixtureValidation::isHomographyCountAccepted(hom.size()))
        return;
    FlowFixture f = m_fixtures.value(name.trimmed());
    f.name = name.trimmed();
    f.hom = hom;
    f.hasHom = true;
    m_fixtures[f.name] = f;
}

void FlowScene::setFixturePose(const QString &name, double row, double col,
                              double angleDeg, double scale)
{
    if (!FixtureValidation::isNameAccepted(name))
        return;
    FlowFixture f = m_fixtures.value(name.trimmed());
    f.name = name.trimmed();
    f.poseRow = row;
    f.poseCol = col;
    f.poseAngle = angleDeg;
    f.poseScale = scale;
    f.hasPose = true;
    m_fixtures[f.name] = f;
}

FlowFixture FlowScene::fixture(const QString &name) const
{
    return m_fixtures.value(name.trimmed());
}

QStringList FlowScene::fixtureNames() const
{
    return m_fixtures.keys();
}

QJsonObject FlowScene::extrasToJson() const
{
    QJsonObject o;
    QJsonArray comments;
    for (CommentGraphicsItem *c : m_comments) {
        if (c)
            comments.append(c->toJson());
    }
    o[QStringLiteral("comments")] = comments;

    // FR1.9 分组：成员用模块号（跨会话稳定），随方案保存/加载并被撤销快照带上
    QJsonArray groups;
    for (NodeGroupItem *g : m_groups) {
        if (g)
            groups.append(g->toJson());
    }
    o[QStringLiteral("nodeGroups")] = groups;

    // FR15.10 运行期子流程：定义（成员=模块号）随方案保存/加载并被撤销快照带上
    QJsonArray subFlows;
    for (const SubFlowDef &d : m_subFlows)
        subFlows.append(d.toJson());
    o[QStringLiteral("subFlows")] = subFlows;
    o[QStringLiteral("flowName")] = m_flowName;   // S2：流程名随方案持久化，触发按名路由保持身份
    o[QStringLiteral("flowMode")] = m_flowMode;   // 每流程运行模式随方案持久化（不是所有流程都要连续）
    o[QStringLiteral("stopOnFailure")] = m_stopOnFailure;   // 判 NG/失败时停止：每流程一份
    o[QStringLiteral("runIntervalMs")] = m_runIntervalMs;     // 每轮间隔：每流程一份（WS-18）
    o[QStringLiteral("roundTimeoutMs")] = m_roundTimeoutMs;   // 单轮超时：每流程一份（WS-18）

    QJsonObject vars;
    for (auto it = m_flowVariables.constBegin(); it != m_flowVariables.constEnd(); ++it) {
        QJsonObject v;
        v[QStringLiteral("type")] = it->type;
        v[QStringLiteral("value")] = QJsonValue::fromVariant(it->value);
        v[QStringLiteral("description")] = it->description;
        vars[it.key()] = v;
    }
    o[QStringLiteral("flowVariables")] = vars;

    QJsonObject fixtures;
    for (auto it = m_fixtures.constBegin(); it != m_fixtures.constEnd(); ++it) {
        QJsonObject f;
        QJsonArray hom;
        for (double d : it->hom)
            hom.append(d);
        f[QStringLiteral("hom")] = hom;
        f[QStringLiteral("poseRow")] = it->poseRow;
        f[QStringLiteral("poseCol")] = it->poseCol;
        f[QStringLiteral("poseAngle")] = it->poseAngle;
        f[QStringLiteral("poseScale")] = it->poseScale;
        f[QStringLiteral("hasHom")] = it->hasHom;
        f[QStringLiteral("hasPose")] = it->hasPose;
        fixtures[it.key()] = f;
    }
    o[QStringLiteral("fixtures")] = fixtures;
    return o;
}

void FlowScene::extrasFromJson(const QJsonObject &json, QStringList *rejected)
{
    m_flowVariables.clear();
    m_fixtures.clear();
    m_subFlows.clear();
    m_flowName = json.value(QStringLiteral("flowName")).toString();   // S2：恢复流程名
    m_flowMode = json.value(QStringLiteral("flowMode")).toInt(1);     // 恢复每流程运行模式（默认软触发）
    // 缺键＝旧方案：先按关处理，由 MainWindow 调 applyLegacyStopOnFailure 套用旧全局设置
    m_stopOnFailureStored = json.contains(QStringLiteral("stopOnFailure"));
    m_stopOnFailure = m_stopOnFailureStored && json.value(QStringLiteral("stopOnFailure")).toBool();
    // 旧方案没有这两项：缺键即 0（与升级前一致：不间隔、不限时）；手工改坏的越界值夹到界面范围
    setRunIntervalMs(json.value(QStringLiteral("runIntervalMs")).toInt(0));
    setRoundTimeoutMs(json.value(QStringLiteral("roundTimeoutMs")).toInt(0));

    const QJsonObject vars = json.value(QStringLiteral("flowVariables")).toObject();
    for (auto it = vars.constBegin(); it != vars.constEnd(); ++it) {
        const QJsonObject v = it.value().toObject();
        FlowVariable fv;
        fv.name = it.key();
        fv.type = v.value(QStringLiteral("type")).toInt(2);
        fv.value = v.value(QStringLiteral("value")).toVariant();
        fv.description = v.value(QStringLiteral("description")).toString();
        m_flowVariables[fv.name] = fv;
    }
    const QJsonObject fixtures = json.value(QStringLiteral("fixtures")).toObject();
    for (auto it = fixtures.constBegin(); it != fixtures.constEnd(); ++it) {
        const QJsonObject f = it.value().toObject();
        // U-31：这一段原来是 `m_fixtures[ff.name] = ff;` 直接写表，绕开了同文件里写侧的两道闸
        // （setFixture 拒空名、setFixtureHomography 拒非「恰好 6 项」）。元素读取用的又是
        // QJsonValue::toDouble()——字符串与缺键一律给 0.0 ⇒ 六个字符串会装成"长度合法的零矩阵"
        // 并被标上 hasHom=true，下游 ⑥ 消费端只查长度（CoordinateTransformNode.cpp:58）⇒ 判绿且输出恒零。
        // 现在载入侧与写侧同一套形，不合形的部分**降级**（而不是整条丢弃：位姿坏了一个键不该连累矩阵），
        // 并把降级原因报出去（静默丢弃的表现是"方案打开后夹具的矩阵不见了"，现场无从下手——同 U-27）。
        // 载入侧校验与降级已收进夹具校验面（切片 B 夹具族首抽）：名字闸与矩阵闸与位姿闸同一口径。
        FlowFixture ff;
        if (!FixtureValidation::loadFixture(it.key(), f, &ff, rejected))
            continue;
        m_fixtures[ff.name] = ff;
    }
    const QJsonArray comments = json.value(QStringLiteral("comments")).toArray();
    for (const QJsonValue &cv : comments) {
        CommentGraphicsItem *item = CommentGraphicsItem::fromJson(cv.toObject());
        if (!item)
            continue;
        item->setFlag(QGraphicsItem::ItemIsMovable, !isEditLocked());
        addItem(item);
        m_comments.append(item);
    }

    // FR1.9 分组：本函数由 ProjectManager::sceneFromJson 在**节点与连线都建好之后**调用，
    // 所以这里能按模块号把成员解析回算子（setMembers 会丢掉已不存在的成员）。
    const QJsonArray groups = json.value(QStringLiteral("nodeGroups")).toArray();
    for (const QJsonValue &gv : groups) {
        NodeGroupItem *group = NodeGroupItem::fromJson(gv.toObject());
        if (!group)
            continue;
        const QJsonObject groupJson = gv.toObject();
        registerLoadedGroup(group, groupJson.value(QStringLiteral("w")).toDouble(),
                            groupJson.value(QStringLiteral("h")).toDouble());
        group->setMembers(group->memberIds());   // 挂进场景后再过滤一次
    }

    // FR15.10 子流程：载入时不按模块号解析节点（成员缺失留给执行时可见报错，
    // 避免载入顺序依赖——本函数虽在节点建好后调用，但成员校验与执行期同一套口径更稳）
    for (const QJsonValue &sv : json.value(QStringLiteral("subFlows")).toArray()) {
        SubFlowDef d = SubFlowDef::fromJson(sv.toObject());
        if (d.isValid())
            m_subFlows.append(d);
    }
    // 全部载完后统一重算一次：多分组叠加折叠的场景下，逐个载入时算不准
    refreshGroupVisibility();
}

vfp::domain::GraphDocument FlowScene::toGraphDocument(QString *error)
{
    if (error) error->clear();
    ProjectManager projectManager;
    const QJsonObject json = projectManager.sceneToJson(this);
    QString parseError;
    vfp::domain::GraphDocument document =
        vfp::domain::fromLegacySceneJson(json, &parseError);
    if (!parseError.isEmpty()) {
        if (error) *error = parseError;
        return {};
    }
    document.flowName = m_flowName;
    return document;
}

bool FlowScene::applyGraphDocument(const vfp::domain::GraphDocument &document,
                                  QString *error)
{
    if (error) error->clear();
    const vfp::domain::ValidateConfig config =
        vfp::domain::makeRegistryValidateConfig(document);
    const auto issues = vfp::domain::validate(document, config);
    if (!issues.isEmpty()) {
        // 端口查询失败（未知类型/描述为空）已由类型检查覆盖；这里不做静默降级。
        if (error) *error = issues.first().message;
        return false;
    }

    ProjectManager projectManager;
    const QJsonObject sceneJson = vfp::domain::toLegacySceneJson(document);
    FlowScene staged;
    projectManager.sceneFromJson(sceneJson, &staged);
    if (staged.nodes().size() != document.nodes.size() ||
        staged.connections().size() != document.edges.size()) {
        if (error) *error = QStringLiteral("图文档无法完整投影到场景");
        return false;
    }

    QString stagedError;
    const auto stagedDocument = staged.toGraphDocument(&stagedError);
    if (!stagedError.isEmpty()) {
        if (error) *error = stagedError;
        return false;
    }
    for (const auto &expected : document.nodes) {
        const auto *actual = vfp::domain::node(stagedDocument, expected.uid);
        if (!actual || actual->moduleId != expected.moduleId ||
            actual->typeId != expected.typeId) {
            if (error) *error = QStringLiteral("图文档节点身份无法完整投影到场景");
            return false;
        }
    }
    for (const auto &expected : document.edges) {
        const auto *actual = vfp::domain::edge(stagedDocument, expected.uid);
        if (!actual || actual->from != expected.from || actual->to != expected.to ||
            actual->fromPort != expected.fromPort || actual->toPort != expected.toPort) {
            if (error) *error = QStringLiteral("图文档连线无法完整投影到场景");
            return false;
        }
    }

    // 所有前置校验通过后才记一次撤销点：失败的投影不应污染撤销栈。
    recordUndo();
    projectManager.sceneFromJson(sceneJson, this);
    return true;
}
