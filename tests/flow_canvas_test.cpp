#include <QtTest>
#include <QGraphicsSceneDragDropEvent>
#include <QElapsedTimer>
#include <QDir>
#include <QImage>
#include <QMimeData>
#include <QPainter>
#include <algorithm>
#include <cmath>

#include "Connection.h"
#include "ConnectionDragHelper.h"
#include "ConnectionGraphicsItem.h"
#include "FlowCanvasStyle.h"
#include "FlowCanvasView.h"
#include "FlowScene.h"
#include "NodeBase.h"
#include "NodeFactory.h"
#include "NodeGraphicsItem.h"
#include "NodeRegistry.h"
#include "Port.h"
#include "PortGraphicsItem.h"

// 画布视觉与交互纵向切片契约测试（对标 VisionMaster 4.4）：
//  ① 连线几何：三次贝塞尔端点/控制点/反向与竖直布局；箭头跟随真实末端切线；14px 命中区；
//  ② 节点卡片：拖拽幽灵与画布节点共用 paintCard token（尺寸/透明边距/分类强调色）；
//  ③ 工具拖入：落点预览存在、不提前建真实节点、对齐吸附、辅助线与自动连线预览同口径；
//  ④ 磁吸连线：释放接近目标端口即可连到高亮端口，取消拖拽不建线。
class FlowCanvasTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();

    void testEdgeGeometryCubicShape();
    void testEdgeGeometryReverseAndVertical();
    void testArrowPolygonAndHitPath();
    void testDragPixmapTokens();
    void testConnectionItemUsesBezierAndHitShape();
    void testDropPreviewSnapAndAutoConnect();
    void testDropPreviewVerticalSnap();
    void testDropPreviewClearedOnLeaveAndLocked();
    void testDropRejectsCategoryMimeText();
    void testParseDropMimeTextRejectsCategoryNames();
    void testConnectionDragHelperSnapsNearestPort();
    void testLargeFlowCanvasFrameBudget();
    void testEagleThumbnailRefreshImpact();
    void testCanvasLayoutAcrossResolutions();
    void dumpCanvasCardsIfRequested();
};

namespace {

/// 暴露受保护的拖放事件处理，供测试直接注入场景拖放事件
class ExposedFlowScene : public FlowScene
{
public:
    using FlowScene::dragEnterEvent;
    using FlowScene::dragMoveEvent;
    using FlowScene::dragLeaveEvent;
    using FlowScene::dropEvent;
};

NodeBase *addDelay(FlowScene *scene, const QPointF &pos)
{
    return scene->createNode(NodeBase::LOGIC, pos, QStringLiteral("延时"));
}

QList<QGraphicsItem *> dropPreviewItems(FlowScene *scene)
{
    QList<QGraphicsItem *> previews;
    for (QGraphicsItem *item : scene->items()) {
        if (item && item->zValue() == 900.0)
            previews.append(item);
    }
    return previews;
}

bool hasConnection(FlowScene *scene, NodeBase *from, int fromPort, NodeBase *to, int toPort)
{
    if (!from || !to)
        return false;
    for (MyProject::Connection *conn : scene->connections()) {
        Port *sp = conn ? conn->sourcePort() : nullptr;
        Port *tp = conn ? conn->targetPort() : nullptr;
        if (sp && tp && sp->node() == from && tp->node() == to
            && from->outputPorts().indexOf(sp) == fromPort
            && to->inputPorts().indexOf(tp) == toPort) {
            return true;
        }
    }
    return false;
}

void configureDragEvent(QGraphicsSceneDragDropEvent &event, const QMimeData *mime,
                        const QPointF &scenePos)
{
    event.setMimeData(mime);
    event.setScenePos(scenePos);
    event.setScreenPos(QPoint(0, 0));
    event.setButtons(Qt::LeftButton);
    event.setPossibleActions(Qt::CopyAction);
    event.setProposedAction(Qt::CopyAction);
}

/// 工具面板拖拽 mime：同时带文本与 palette id（与 MainWindow 拖出时一致）
void fillDelayMime(QMimeData &mime)
{
    mime.setText(QStringLiteral("延时"));
    mime.setData(NodeFactory::toolPaletteMimeFormat(), QByteArray("DelayNode"));
}

bool colorNear(const QColor &actual, const QColor &expected, int tolerance)
{
    return qAbs(actual.red() - expected.red()) <= tolerance
           && qAbs(actual.green() - expected.green()) <= tolerance
           && qAbs(actual.blue() - expected.blue()) <= tolerance;
}

/// 取场景里唯一的连线拖拽辅助项
ConnectionDragHelper *findDragHelper(FlowScene *scene)
{
    for (QGraphicsItem *item : scene->items()) {
        if (auto *helper = dynamic_cast<ConnectionDragHelper *>(item))
            return helper;
    }
    return nullptr;
}

}   // namespace

void FlowCanvasTest::initTestCase()
{
    registerAllNodes();
}

void FlowCanvasTest::testEdgeGeometryCubicShape()
{
    const QPointF source(0.0, 0.0);
    const QPointF target(200.0, 100.0);
    const FlowCanvasStyle::EdgeGeometry geom = FlowCanvasStyle::edgeGeometry(source, target);

    QCOMPARE(geom.start, source);
    QCOMPARE(geom.end, target);
    QVERIFY(!geom.path.isEmpty());
    QCOMPARE(geom.path.pointAtPercent(0.0), source);
    QCOMPARE(geom.path.pointAtPercent(1.0), target);

    // 两端保持水平切线：控制点与端点同 Y，水平位移为 max(56, |dx|/2)
    const qreal expectedCtrl = qMax(56.0, qAbs(target.x() - source.x()) * 0.5);
    QCOMPARE(geom.control1, QPointF(source.x() + expectedCtrl, source.y()));
    QCOMPARE(geom.control2, QPointF(target.x() - expectedCtrl, target.y()));

    // 三次贝塞尔：前段从源端水平出发，应落在直线弦下方（不是二次曲线/直线）
    const QPointF quarter = geom.path.pointAtPercent(0.25);
    const qreal chordY = target.y() * quarter.x() / target.x();
    QVERIFY2(quarter.y() < chordY - 5.0,
             qPrintable(QStringLiteral("quarter=(%1,%2) chordY=%3")
                            .arg(quarter.x()).arg(quarter.y()).arg(chordY)));
}

void FlowCanvasTest::testEdgeGeometryReverseAndVertical()
{
    // 反向连线（目标在源左侧）：控制点额外外扩，避免曲线紧贴节点
    const QPointF source(300.0, 100.0);
    const QPointF target(100.0, 100.0);
    const FlowCanvasStyle::EdgeGeometry reverse = FlowCanvasStyle::edgeGeometry(source, target);
    const qreal dx = qAbs(target.x() - source.x());
    const qreal expectedCtrl = qMax(qMax(56.0, dx * 0.5), 76.0 + dx * 0.35);
    QCOMPARE(reverse.control1, QPointF(source.x() + expectedCtrl, source.y()));
    QCOMPARE(reverse.control2, QPointF(target.x() - expectedCtrl, target.y()));
    QCOMPARE(reverse.path.pointAtPercent(0.0), source);
    QCOMPARE(reverse.path.pointAtPercent(1.0), target);

    // 竖直连线（dx=0）：仍按水平切线形成平滑 S 形，控制点偏移 56
    const QPointF top(50.0, 0.0);
    const QPointF bottom(50.0, 200.0);
    const FlowCanvasStyle::EdgeGeometry vertical = FlowCanvasStyle::edgeGeometry(top, bottom);
    QCOMPARE(vertical.control1, QPointF(top.x() + 56.0, top.y()));
    QCOMPARE(vertical.control2, QPointF(bottom.x() - 56.0, bottom.y()));
    const QPointF firstQuarter = vertical.path.pointAtPercent(0.25);
    const QPointF thirdQuarter = vertical.path.pointAtPercent(0.75);
    QVERIFY2(firstQuarter.x() > top.x() + 5.0,
             "竖直连线前半段应向右鼓出");
    QVERIFY2(thirdQuarter.x() < top.x() - 5.0,
             "竖直连线后半段应向左鼓出");
}

void FlowCanvasTest::testArrowPolygonAndHitPath()
{
    QVERIFY(FlowCanvasStyle::arrowPolygon(QPointF(5.0, 5.0), QPointF(5.0, 5.0)).isEmpty());
    QVERIFY(FlowCanvasStyle::arrowPolygon(QPointF(5.0, 5.0), QPointF(0.0, 0.0), 0.0).isEmpty());

    // 箭头尖端 = 连线终点，底边中心 = tip - dir * size，且沿真实末端切线方向
    const FlowCanvasStyle::EdgeGeometry geom =
        FlowCanvasStyle::edgeGeometry(QPointF(0.0, 0.0), QPointF(200.0, 100.0));
    // 水平切线末端：control2=(100,100)，end=(200,100) → 箭头沿 +X
    const QPolygonF arrow = FlowCanvasStyle::arrowPolygon(geom.end, geom.control2);
    QCOMPARE(arrow.size(), 3);
    QCOMPARE(arrow.at(0), geom.end);
    const QPointF baseCenter = (arrow.at(1) + arrow.at(2)) * 0.5;
    QVERIFY2(qAbs(baseCenter.x() - (geom.end.x() - FlowCanvasStyle::kArrowSize)) < 1e-6,
             qPrintable(QStringLiteral("baseCenter.x=%1").arg(baseCenter.x())));
    QVERIFY2(qAbs(baseCenter.y() - geom.end.y()) < 1e-6,
             qPrintable(QStringLiteral("baseCenter.y=%1").arg(baseCenter.y())));
    QVERIFY2(qAbs(QLineF(arrow.at(1), arrow.at(2)).length()
                  - 2.0 * FlowCanvasStyle::kArrowSize * 0.52) < 0.01,
             "箭头底边宽度应与 kArrowSize 成比例");

    // 命中区：沿路径加宽到 14px（半宽 7px），5px 偏移命中、12px 偏移不命中
    QPainterPath straight;
    straight.moveTo(0.0, 0.0);
    straight.cubicTo(60.0, 0.0, 140.0, 0.0, 200.0, 0.0);
    const QPainterPath hit = FlowCanvasStyle::connectionHitPath(straight);
    QVERIFY(hit.contains(QPointF(100.0, 0.0)));
    QVERIFY(hit.contains(QPointF(100.0, 5.0)));
    QVERIFY(!hit.contains(QPointF(100.0, 12.0)));
}

void FlowCanvasTest::testDragPixmapTokens()
{
    const QPixmap pixmap =
        NodeGraphicsItem::renderDragPixmap(QStringLiteral("延时"), NodeBase::LOGIC);
    QVERIFY(!pixmap.isNull());
    QCOMPARE(pixmap.devicePixelRatio(), 2.0);
    QCOMPARE(pixmap.deviceIndependentSize().width(), 204.0);
    QCOMPARE(pixmap.deviceIndependentSize().height(), 96.0);

    const QImage image = pixmap.toImage();
    QVERIFY(image.hasAlphaChannel());
    // 角落落在 8px 透明边距内
    QCOMPARE(image.pixelColor(2, 2).alpha(), 0);

    auto logicalPixel = [&image](qreal lx, qreal ly) {
        return image.pixelColor(qRound(lx * 2.0), qRound(ly * 2.0));
    };
    // 卡片本体非透明（0.82 半透明幽灵：alpha≈209）
    const QColor body = logicalPixel(68.0, 48.0);
    QVERIFY2(body.alpha() >= 190 && body.alpha() <= 225,
             qPrintable(QStringLiteral("body alpha=%1").arg(body.alpha())));

    // 左侧分类强调条使用与画布节点一致的分类色
    const qreal stripeX = FlowCanvasStyle::kCardMargin + 2.0;
    const qreal stripeY = FlowCanvasStyle::kCardMargin + FlowCanvasStyle::kNodeHeight * 0.5;
    const QColor logicStripe = logicalPixel(stripeX, stripeY);
    // 0.82 半透明合成会让强调色与卡片底色混合，允许通道容差 40
    QVERIFY2(colorNear(logicStripe, FlowCanvasStyle::accentColor(int(NodeBase::LOGIC)), 40),
             qPrintable(QStringLiteral("logic stripe=(%1,%2,%3) expected=(%4,%5,%6)")
                            .arg(logicStripe.red()).arg(logicStripe.green()).arg(logicStripe.blue())
                            .arg(FlowCanvasStyle::accentColor(int(NodeBase::LOGIC)).red())
                            .arg(FlowCanvasStyle::accentColor(int(NodeBase::LOGIC)).green())
                            .arg(FlowCanvasStyle::accentColor(int(NodeBase::LOGIC)).blue())));
    // 强调条叠在不透明底色的半透明卡片上：alpha ≈ 209 + (1-0.82)*209 ≈ 247
    QVERIFY2(logicStripe.alpha() >= 235 && logicStripe.alpha() <= 255,
             qPrintable(QStringLiteral("stripe alpha=%1").arg(logicStripe.alpha())));

    const QPixmap measurePixmap =
        NodeGraphicsItem::renderDragPixmap(QStringLiteral("测量"), NodeBase::MEASUREMENT);
    QVERIFY(!measurePixmap.isNull());
    const QImage measureImage = measurePixmap.toImage();
    const QColor measureStripe = measureImage.pixelColor(qRound(stripeX * 2.0), qRound(stripeY * 2.0));
    QVERIFY2(colorNear(measureStripe, FlowCanvasStyle::accentColor(int(NodeBase::MEASUREMENT)), 40),
             "不同分类的强调条应使用各自分类色");
    QVERIFY(measureStripe != logicStripe);
}

void FlowCanvasTest::testConnectionItemUsesBezierAndHitShape()
{
    FlowScene scene;
    NodeBase *source = addDelay(&scene, QPointF(100.0, 100.0));
    NodeBase *target = addDelay(&scene, QPointF(320.0, 140.0));
    QVERIFY(source && target);
    MyProject::Connection *connection =
        scene.createConnection(source->outputPorts().first(), target->inputPorts().first(), true);
    QVERIFY(connection);
    ConnectionGraphicsItem *item = scene.getGraphicsItemForConnection(connection);
    QVERIFY(item);
    item->updatePath();

    const QPointF sourcePos = source->outputPorts().first()->position();
    const QPointF targetPos = target->inputPorts().first()->position();
    const FlowCanvasStyle::EdgeGeometry geom =
        FlowCanvasStyle::edgeGeometry(sourcePos, targetPos);

    // 包围盒覆盖三次贝塞尔路径 + 箭头 + 描边余量
    QVERIFY(!item->boundingRect().isEmpty());
    QVERIFY(item->boundingRect().contains(geom.path.boundingRect()));
    QVERIFY(item->boundingRect().contains(geom.end));

    // 14px 命中区：曲线中点法向偏移 5px 命中、12px 不命中
    const QPointF mid = geom.path.pointAtPercent(0.5);
    const QPointF tangent = geom.path.pointAtPercent(0.52) - geom.path.pointAtPercent(0.48);
    const qreal tangentLen = std::hypot(tangent.x(), tangent.y());
    QVERIFY(tangentLen > 1e-6);
    const QPointF normal(-tangent.y() / tangentLen, tangent.x() / tangentLen);
    QVERIFY2(item->shape().contains(mid + normal * 5.0),
             "连线命中区应覆盖路径两侧 5px");
    QVERIFY2(!item->shape().contains(mid + normal * 12.0),
             "连线命中区不应扩散到路径两侧 12px");
}

void FlowCanvasTest::testDropPreviewSnapAndAutoConnect()
{
    ExposedFlowScene scene;
    NodeBase *existing = addDelay(&scene, QPointF(100.0, 100.0));
    QVERIFY(existing);
    QCOMPARE(existing->outputPorts().size(), 1);

    QMimeData mime;
    fillDelayMime(mime);

    // 拖入点与已有节点右侧间隙 20px、竖直中心差 5px：应出现预览并磁吸对齐中心 Y
    const qreal cardW = FlowCanvasStyle::kNodeWidth;
    const qreal dropX = 100.0 + cardW + 20.0;
    QGraphicsSceneDragDropEvent enter(QEvent::GraphicsSceneDragEnter);
    configureDragEvent(enter, &mime, QPointF(dropX, 105.0));
    scene.dragEnterEvent(&enter);
    QVERIFY(enter.isAccepted());
    QCOMPARE(scene.nodes().size(), 1);   // 预览阶段不得提前建真实节点
    QList<QGraphicsItem *> previews = dropPreviewItems(&scene);
    QCOMPARE(previews.size(), 1);
    const QRectF snapped = previews.first()->boundingRect();
    QVERIFY2(snapped.contains(QPointF(dropX + cardW * 0.5, 140.0)),
             qPrintable(QStringLiteral("preview rect=(%1,%2,%3,%4)")
                            .arg(snapped.left()).arg(snapped.top())
                            .arg(snapped.width()).arg(snapped.height())));
    // 对齐辅助线从已有节点左缘外扩 22px，到新卡片右缘外扩 22px
    QVERIFY2(qAbs(snapped.left() - 78.0) < 0.01,
             qPrintable(QStringLiteral("guide left=%1").arg(snapped.left())));
    QVERIFY2(qAbs(snapped.right() - (dropX + cardW + 22.0)) < 0.01,
             qPrintable(QStringLiteral("guide right=%1").arg(snapped.right())));

    // 移到远处：预览跟随且无连线/辅助线，仅卡片 + 透明边距
    QGraphicsSceneDragDropEvent move(QEvent::GraphicsSceneDragMove);
    configureDragEvent(move, &mime, QPointF(500.0, 500.0));
    scene.dragMoveEvent(&move);
    QVERIFY(move.isAccepted());
    previews = dropPreviewItems(&scene);
    QCOMPARE(previews.size(), 1);
    const QRectF far = previews.first()->boundingRect();
    QVERIFY2(qAbs(far.left() - 490.0) < 0.01 && qAbs(far.top() - 490.0) < 0.01,
             qPrintable(QStringLiteral("far rect=(%1,%2)").arg(far.left()).arg(far.top())));
    QCOMPARE(scene.nodes().size(), 1);

    // 离开画布：预览清理，场景仍只有原节点
    QGraphicsSceneDragDropEvent leave(QEvent::GraphicsSceneDragLeave);
    leave.setMimeData(&mime);
    scene.dragLeaveEvent(&leave);
    QVERIFY(dropPreviewItems(&scene).isEmpty());
    QCOMPARE(scene.nodes().size(), 1);

    // 再次拖入并松手：节点落在同一吸附位置，并连到预览中的同一对端口
    QGraphicsSceneDragDropEvent reenter(QEvent::GraphicsSceneDragEnter);
    configureDragEvent(reenter, &mime, QPointF(dropX, 108.0));
    scene.dragEnterEvent(&reenter);
    QCOMPARE(dropPreviewItems(&scene).size(), 1);

    QGraphicsSceneDragDropEvent drop(QEvent::GraphicsSceneDrop);
    configureDragEvent(drop, &mime, QPointF(dropX, 108.0));
    scene.dropEvent(&drop);
    QVERIFY(drop.isAccepted());
    QVERIFY(dropPreviewItems(&scene).isEmpty());
    QCOMPARE(scene.nodes().size(), 2);

    NodeBase *added = nullptr;
    for (NodeBase *node : scene.nodes()) {
        if (node != existing)
            added = node;
    }
    QVERIFY(added);
    QCOMPARE(added->position(), QPointF(dropX, 100.0));
    QCOMPARE(scene.connections().size(), 1);
    QVERIFY2(hasConnection(&scene, existing, 0, added, 0),
             "松手后应建立预览中显示的端口连线");
}

void FlowCanvasTest::testDropPreviewVerticalSnap()
{
    ExposedFlowScene scene;
    NodeBase *existing = addDelay(&scene, QPointF(300.0, 100.0));
    QVERIFY(existing);

    QMimeData mime;
    fillDelayMime(mime);

    // 已有节点正下方：水平中心差 5px、竖直间隙 20px → 吸附对齐中心 X 并自动连线
    QGraphicsSceneDragDropEvent enter(QEvent::GraphicsSceneDragEnter);
    configureDragEvent(enter, &mime, QPointF(295.0, 200.0));
    scene.dragEnterEvent(&enter);
    QCOMPARE(dropPreviewItems(&scene).size(), 1);

    QGraphicsSceneDragDropEvent drop(QEvent::GraphicsSceneDrop);
    configureDragEvent(drop, &mime, QPointF(295.0, 200.0));
    scene.dropEvent(&drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(scene.nodes().size(), 2);

    NodeBase *added = nullptr;
    for (NodeBase *node : scene.nodes()) {
        if (node != existing)
            added = node;
    }
    QVERIFY(added);
    QCOMPARE(added->position(), QPointF(300.0, 200.0));
    QVERIFY2(hasConnection(&scene, existing, 0, added, 0),
             "竖直串联应连到已有节点输出 → 新节点输入");
}

void FlowCanvasTest::testDropPreviewClearedOnLeaveAndLocked()
{
    ExposedFlowScene scene;
    NodeBase *existing = addDelay(&scene, QPointF(100.0, 100.0));
    QVERIFY(existing);
    scene.setEditLocked(true);

    QMimeData mime;
    fillDelayMime(mime);
    QGraphicsSceneDragDropEvent enter(QEvent::GraphicsSceneDragEnter);
    configureDragEvent(enter, &mime, QPointF(240.0, 105.0));
    scene.dragEnterEvent(&enter);
    QVERIFY2(!enter.isAccepted(), "编辑锁定时拖入必须被拒绝");
    QVERIFY(dropPreviewItems(&scene).isEmpty());
    QCOMPARE(scene.nodes().size(), 1);

    // 锁定期间移动也不得生成预览
    QGraphicsSceneDragDropEvent move(QEvent::GraphicsSceneDragMove);
    configureDragEvent(move, &mime, QPointF(240.0, 105.0));
    scene.dragMoveEvent(&move);
    QVERIFY(!move.isAccepted());
    QVERIFY(dropPreviewItems(&scene).isEmpty());
}

void FlowCanvasTest::testParseDropMimeTextRejectsCategoryNames()
{
    NodeBase::NodeType type = NodeBase::LOGIC;
    QString nodeName;
    QVERIFY2(!NodeFactory::parseDropMimeText(QStringLiteral("图像处理"), type, nodeName),
             "分类名不能解析成可投放算子");
    QVERIFY2(!NodeFactory::parseDropMimeText(QStringLiteral("Image Processing"), type, nodeName),
             "英文分类名不能解析成可投放算子");
    QVERIFY2(!NodeFactory::parseDropMimeText(QStringLiteral("测量"), type, nodeName),
             "分类名不能解析成可投放算子");
    QVERIFY(NodeFactory::parseDropMimeText(QStringLiteral("二值化"), type, nodeName));
    QCOMPARE(nodeName, QStringLiteral("二值化"));
}

void FlowCanvasTest::testDropRejectsCategoryMimeText()
{
    ExposedFlowScene scene;
    QMimeData mime;
    mime.setText(QStringLiteral("图像处理"));

    QGraphicsSceneDragDropEvent enter(QEvent::GraphicsSceneDragEnter);
    configureDragEvent(enter, &mime, QPointF(160.0, 160.0));
    scene.dragEnterEvent(&enter);
    QVERIFY2(!enter.isAccepted(), "分类名拖入必须被拒绝");
    QCOMPARE(scene.nodes().size(), 0);

    QGraphicsSceneDragDropEvent drop(QEvent::GraphicsSceneDrop);
    configureDragEvent(drop, &mime, QPointF(160.0, 160.0));
    scene.dropEvent(&drop);
    QCOMPARE(scene.nodes().size(), 0);
    for (NodeBase *node : scene.nodes()) {
        QVERIFY2(node && node->name() != QStringLiteral("图像处理"),
                 "画布上不能出现分类占位节点");
    }
}

void FlowCanvasTest::testConnectionDragHelperSnapsNearestPort()
{
    FlowScene scene;
    NodeBase *source = addDelay(&scene, QPointF(0.0, 0.0));
    NodeBase *target = addDelay(&scene, QPointF(300.0, 20.0));
    QVERIFY(source && target);
    NodeGraphicsItem *sourceItem = scene.getGraphicsItemForNode(source);
    NodeGraphicsItem *targetItem = scene.getGraphicsItemForNode(target);
    QVERIFY(sourceItem && targetItem);
    PortGraphicsItem *sourcePort =
        sourceItem->getPortGraphicsItem(source->outputPorts().first());
    PortGraphicsItem *targetPort =
        targetItem->getPortGraphicsItem(target->inputPorts().first());
    QVERIFY(sourcePort && targetPort);

    ConnectionDragHelper *helper = findDragHelper(&scene);
    QVERIFY(helper);
    int createdCount = 0;
    connect(helper, &ConnectionDragHelper::connectionCreated, this,
            [&createdCount](Port *, Port *) { ++createdCount; });

    helper->startDrag(sourcePort, sourcePort->scenePos());
    QVERIFY(helper->isDragging());
    const QPointF targetPos = targetPort->scenePos();
    // 距目标端口约 14px（< 28px 磁吸半径）松开：应吸附到目标端口并建线
    helper->updateDrag(targetPos + QPointF(-12.0, 8.0));
    QVERIFY2(helper->boundingRect().contains(targetPos),
             "磁吸后的预览线终点应指向目标端口");
    helper->endDrag();
    QVERIFY(!helper->isDragging());
    QCOMPARE(createdCount, 1);
    QCOMPARE(scene.connections().size(), 1);
    QVERIFY(hasConnection(&scene, source, 0, target, 0));

    // 取消拖拽：即使靠近目标端口也不得建线
    FlowScene cancelScene;
    NodeBase *cancelSource = addDelay(&cancelScene, QPointF(0.0, 0.0));
    NodeBase *cancelTarget = addDelay(&cancelScene, QPointF(300.0, 20.0));
    QVERIFY(cancelSource && cancelTarget);
    NodeGraphicsItem *cancelSourceItem = cancelScene.getGraphicsItemForNode(cancelSource);
    NodeGraphicsItem *cancelTargetItem = cancelScene.getGraphicsItemForNode(cancelTarget);
    QVERIFY(cancelSourceItem && cancelTargetItem);
    PortGraphicsItem *cancelSourcePort =
        cancelSourceItem->getPortGraphicsItem(cancelSource->outputPorts().first());
    PortGraphicsItem *cancelTargetPort =
        cancelTargetItem->getPortGraphicsItem(cancelTarget->inputPorts().first());
    QVERIFY(cancelSourcePort && cancelTargetPort);
    ConnectionDragHelper *cancelHelper = findDragHelper(&cancelScene);
    QVERIFY(cancelHelper);
    int cancelCreatedCount = 0;
    connect(cancelHelper, &ConnectionDragHelper::connectionCreated, this,
            [&cancelCreatedCount](Port *, Port *) { ++cancelCreatedCount; });
    cancelHelper->startDrag(cancelSourcePort, cancelSourcePort->scenePos());
    cancelHelper->updateDrag(cancelTargetPort->scenePos() + QPointF(-10.0, 0.0));
    cancelHelper->cancelDrag();
    QVERIFY(!cancelHelper->isDragging());
    QCOMPARE(cancelCreatedCount, 0);
    QCOMPARE(cancelScene.connections().size(), 0);
}

void FlowCanvasTest::testLargeFlowCanvasFrameBudget()
{
    // OP-060C：120 节点 / 119 连线的较大流程，拖动节点时同步重绘视口的帧耗时采集。
    // 口径：fitToFlow 后 1280x720 视口整帧 repaint（含卡片绘制、贝塞尔连线重算与重绘、箭头/文本/图标）。
    const int nodeCount = 120;
    FlowScene scene;
    scene.beginUndoBatch();
    QList<NodeBase *> nodes;
    nodes.reserve(nodeCount);
    for (int i = 0; i < nodeCount; ++i) {
        const qreal x = 100.0 + (i % 12) * 160.0;
        const qreal y = 100.0 + (i / 12) * 110.0;
        NodeBase *node = addDelay(&scene, QPointF(x, y));
        QVERIFY(node);
        nodes.append(node);
    }
    int connectionCount = 0;
    for (int i = 0; i + 1 < nodes.size(); ++i) {
        if (scene.createConnection(nodes.at(i)->outputPorts().first(),
                                   nodes.at(i + 1)->inputPorts().first())) {
            ++connectionCount;
        }
    }
    scene.endUndoBatch();
    QCOMPARE(scene.nodes().size(), nodeCount);
    QCOMPARE(connectionCount, nodeCount - 1);

    FlowCanvasView view(&scene);
    view.resize(1280, 720);
    QCoreApplication::processEvents();
    view.fitToFlow();
    QCoreApplication::processEvents();

    NodeGraphicsItem *dragged = scene.getGraphicsItemForNode(nodes.first());
    QVERIFY(dragged);
    const QSize viewportSize = view.viewport()->size();
    QVERIFY2(viewportSize.width() > 300 && viewportSize.height() > 200, "视口尺寸异常");

    // 不依赖窗口显示（CI/无桌面会话下 show 不可用）：把 viewport 同步渲染到离屏图像，
    // 路径与 QGraphicsView 实际绘制一致（经 QWidget::render 触发 QGraphicsView::paintEvent）。
    QImage frameBuffer(viewportSize, QImage::Format_ARGB32_Premultiplied);
    frameBuffer.fill(Qt::transparent);
    {
        QPainter warmupPainter(&frameBuffer);
        view.viewport()->render(&warmupPainter);
    }
    bool sawNonTransparent = false;
    for (int y = 0; y < frameBuffer.height() && !sawNonTransparent; y += 8) {
        for (int x = 0; x < frameBuffer.width(); x += 8) {
            if (qAlpha(frameBuffer.pixel(x, y)) != 0) {
                sawNonTransparent = true;
                break;
            }
        }
    }
    QVERIFY2(sawNonTransparent, "离屏渲染未产生像素，画布帧测试无效");

    // 拖拽帧：60 帧为一轮，连续测 3 轮，用 3 轮 p95 的中位数判定（阈值仍为 33ms 不放宽）。
    // 单轮 60 帧在整机瞬时干扰（杀毒/后台任务）下可能整轮被抬高；真实性能回归会抬高每一轮，
    // 中位数判据仍能拦住；全部 3 轮读数与最差轮 p95 一并输出供追溯。
    const int frames = 60;
    const int dragTrials = 3;
    struct DragTrial {
        double p50 = 0.0;
        double p95 = 0.0;
        double p99 = 0.0;
        double maxMs = 0.0;
    };
    QList<DragTrial> trialStats;
    trialStats.reserve(dragTrials);
    for (int trial = 0; trial < dragTrials; ++trial) {
        QList<double> frameMs;
        frameMs.reserve(frames);
        for (int frame = 0; frame < frames; ++frame) {
            // 交替 ±1px 移动并同步几何/连线，模拟拖拽中的连续帧
            dragged->moveBy((frame % 2 == 0) ? 1.0 : -1.0, 0.0);
            dragged->syncNodeGeometry();
            QElapsedTimer timer;
            timer.start();
            frameBuffer.fill(Qt::transparent);
            QPainter painter(&frameBuffer);
            view.viewport()->render(&painter);
            painter.end();
            frameMs.append(double(timer.nsecsElapsed()) / 1.0e6);
        }
        std::sort(frameMs.begin(), frameMs.end());
        auto percentile = [&frameMs](int percent) {
            const int index = qBound(0, int((frameMs.size() - 1) * percent / 100.0), frameMs.size() - 1);
            return frameMs.at(index);
        };
        DragTrial stat;
        stat.p50 = percentile(50);
        stat.p95 = percentile(95);
        stat.p99 = percentile(99);
        stat.maxMs = frameMs.last();
        trialStats.append(stat);
    }
    QList<DragTrial> sortedTrials = trialStats;
    std::sort(sortedTrials.begin(), sortedTrials.end(),
              [](const DragTrial &a, const DragTrial &b) { return a.p95 < b.p95; });
    const DragTrial representative = sortedTrials.at(sortedTrials.size() / 2);
    const double p50 = representative.p50;
    const double p95 = representative.p95;
    const double p99 = representative.p99;
    const double worstTrialP95 = sortedTrials.last().p95;

    // 缩放帧：交替缩放 2%，覆盖视图变换变化时的重绘。缩放动作与随后的视口重绘计入同一帧：
    // 首帧包含旧视口快照抓取（缩放预览层起点），其余帧命中缩放预览快照路径；
    // 预览静止 120ms 后的整帧重绘由真实事件循环触发，不在本离屏采集范围内。
    const double zoomStep = 1.02;
    const int zoomFrames = 30;
    QList<double> zoomMs;
    zoomMs.reserve(zoomFrames);
    for (int frame = 0; frame < zoomFrames; ++frame) {
        QElapsedTimer timer;
        timer.start();
        view.zoomBy((frame % 2 == 0) ? (1.0 / zoomStep) : zoomStep);
        frameBuffer.fill(Qt::transparent);
        QPainter painter(&frameBuffer);
        view.viewport()->render(&painter);
        painter.end();
        zoomMs.append(double(timer.nsecsElapsed()) / 1.0e6);
    }
    std::sort(zoomMs.begin(), zoomMs.end());
    const double zoomP50 = zoomMs.at(zoomMs.size() / 2);
    const double zoomP95 = zoomMs.at(qMin(int(zoomMs.size() - 1), int(zoomMs.size() * 95 / 100)));
    const double zoomP99 = zoomMs.last();

    qInfo("CANVAS_FRAME_BENCH nodes=%d connections=%d viewport=%dx%d drag_frames=%d drag_trials=%d "
          "drag_trial_p95_ms=%.2f/%.2f/%.2f drag_worst_p95_ms=%.2f "
          "drag_p50_ms=%.2f drag_p95_ms=%.2f drag_p99_ms=%.2f drag_max_ms=%.2f "
          "zoom_frames=%d zoom_p50_ms=%.2f zoom_p95_ms=%.2f zoom_p99_ms=%.2f zoom_max_ms=%.2f",
          nodeCount, connectionCount, viewportSize.width(), viewportSize.height(), frames, dragTrials,
          trialStats.at(0).p95, trialStats.at(1).p95, trialStats.at(2).p95, worstTrialP95,
          p50, p95, p99, representative.maxMs, zoomFrames, zoomP50, zoomP95, zoomP99, zoomMs.last());

    // OP-060C SLO：120 节点/119 连线、1261x701 视口拖拽/缩放帧耗时 p95 ≤ 33ms（约 30fps 下限）。
    // 拖拽取 3 轮 p95 的中位轮判定（阈值不变）；缩放首帧需抓取旧视口快照，
    // 其单次尖峰体现在 max/p99 读数中，p50/p95 反映连续缩放稳态。
    QVERIFY2(p50 < 33.0,
             qPrintable(QStringLiteral("大流程画布拖拽帧耗时中位数 %1ms 超出 33ms 预算")
                            .arg(p50, 0, 'f', 2)));
    QVERIFY2(p95 < 33.0,
             qPrintable(QStringLiteral("大流程画布拖拽 3 轮中位 p95 %1ms 超出 33ms 预算（各轮 p95：%2/%3/%4ms）")
                            .arg(p95, 0, 'f', 2)
                            .arg(trialStats.at(0).p95, 0, 'f', 2)
                            .arg(trialStats.at(1).p95, 0, 'f', 2)
                            .arg(trialStats.at(2).p95, 0, 'f', 2)));
    QVERIFY2(zoomP50 < 33.0,
             qPrintable(QStringLiteral("大流程画布缩放帧耗时中位数 %1ms 超出 33ms 预算")
                            .arg(zoomP50, 0, 'f', 2)));
    QVERIFY2(zoomP95 < 33.0,
             qPrintable(QStringLiteral("大流程画布缩放帧耗时 p95 %1ms 超出 33ms 预算")
                            .arg(zoomP95, 0, 'f', 2)));
}

void FlowCanvasTest::testEagleThumbnailRefreshImpact()
{
    // OP-060C：鹰眼缩略图刷新成本与对拖拽帧的影响。
    // 120 节点/119 连线场景下测量 176x116 缩略图渲染耗时（10 次取中位/p95），
    // 并模拟每帧之间刷新缩略图后主视口拖拽帧 p95：缩略图必须走轻量示意渲染，
    // 不能逐图元完整绘制（原 scene->render 约 21ms/次）或令节点设备缓存失效。
    const int nodeCount = 120;
    FlowScene scene;
    scene.beginUndoBatch();
    QList<NodeBase *> nodes;
    nodes.reserve(nodeCount);
    for (int i = 0; i < nodeCount; ++i) {
        const qreal x = 100.0 + (i % 12) * 160.0;
        const qreal y = 100.0 + (i / 12) * 110.0;
        NodeBase *node = addDelay(&scene, QPointF(x, y));
        QVERIFY(node);
        nodes.append(node);
    }
    for (int i = 0; i + 1 < nodes.size(); ++i) {
        scene.createConnection(nodes.at(i)->outputPorts().first(),
                               nodes.at(i + 1)->inputPorts().first());
    }
    scene.endUndoBatch();

    FlowCanvasView view(&scene);
    view.resize(1280, 720);
    QCoreApplication::processEvents();
    view.fitToFlow();
    QCoreApplication::processEvents();

    NodeGraphicsItem *dragged = scene.getGraphicsItemForNode(nodes.first());
    QVERIFY(dragged);
    const QSize viewportSize = view.viewport()->size();
    QImage frameBuffer(viewportSize, QImage::Format_ARGB32_Premultiplied);
    frameBuffer.fill(Qt::transparent);
    {
        QPainter p(&frameBuffer);
        view.viewport()->render(&p);
    }

    const QRectF bounds = scene.itemsBoundingRect();
    const QSize thumbSize(176, 116);
    QElapsedTimer firstThumbTimer;
    firstThumbTimer.start();
    const QPixmap firstThumb = renderFlowEagleThumbnail(&scene, bounds, thumbSize, 1.0);
    const double firstThumbMs = double(firstThumbTimer.nsecsElapsed()) / 1.0e6;
    QVERIFY2(!firstThumb.isNull(), "鹰眼缩略图渲染失败");
    QCOMPARE(firstThumb.size(), thumbSize);
    const QRgb background = FlowCanvasStyle::canvasBackground().rgb();
    const QImage thumbImage = firstThumb.toImage();
    int changedPixels = 0;
    int cardPixels = 0;
    const QRgb cardFill = FlowCanvasStyle::cardFill().rgb();
    for (int y = 0; y < thumbImage.height(); y += 2) {
        for (int x = 0; x < thumbImage.width(); x += 2) {
            const QRgb px = thumbImage.pixel(x, y);
            if (px != background)
                ++changedPixels;
            if (px == cardFill)
                ++cardPixels;
        }
    }
    QVERIFY2(changedPixels > 100,
             qPrintable(QStringLiteral("鹰眼缩略图未绘出节点/连线（非背景像素 %1）").arg(changedPixels)));
    QVERIFY2(cardPixels > 0,
             "鹰眼缩略图未绘出节点卡片（只有连线或空白）");

    const int thumbReps = 10;
    QList<double> thumbMs;
    thumbMs.reserve(thumbReps);
    for (int i = 0; i < thumbReps; ++i) {
        QElapsedTimer timer;
        timer.start();
        const QPixmap thumb = renderFlowEagleThumbnail(&scene, bounds, thumbSize, 1.0);
        thumbMs.append(double(timer.nsecsElapsed()) / 1.0e6);
        QVERIFY(!thumb.isNull());
    }
    std::sort(thumbMs.begin(), thumbMs.end());
    const double thumbP50 = thumbMs.at(thumbMs.size() / 2);
    const double thumbP95 = thumbMs.at(qMin(int(thumbMs.size() - 1),
                                            int(thumbMs.size() * 95 / 100)));

    const int frames = 20;
    QList<double> withThumbMs;
    withThumbMs.reserve(frames);
    for (int frame = 0; frame < frames; ++frame) {
        dragged->moveBy((frame % 2 == 0) ? 1.0 : -1.0, 0.0);
        dragged->syncNodeGeometry();
        // 模拟拖拽中鹰眼缩略图刷新（不计入主帧计时，只验证不拖慢主视口缓存/绘制）
        const QPixmap thumb = renderFlowEagleThumbnail(&scene, bounds, thumbSize, 1.0);
        Q_UNUSED(thumb);
        QElapsedTimer timer;
        timer.start();
        frameBuffer.fill(Qt::transparent);
        {
            QPainter p(&frameBuffer);
            view.viewport()->render(&p);
        }
        withThumbMs.append(double(timer.nsecsElapsed()) / 1.0e6);
    }
    std::sort(withThumbMs.begin(), withThumbMs.end());
    const double withThumbP50 = withThumbMs.at(withThumbMs.size() / 2);
    const double withThumbP95 = withThumbMs.at(qMin(int(withThumbMs.size() - 1),
                                                    int(withThumbMs.size() * 95 / 100)));

    qInfo("EAGLE_THUMB_BENCH nodes=%d connections=%d thumb=%dx%d changed_pixels=%d "
          "first_thumb_ms=%.2f thumb_p50_ms=%.2f thumb_p95_ms=%.2f "
          "with_thumb_p50_ms=%.2f with_thumb_p95_ms=%.2f",
          nodeCount, nodeCount - 1, thumbSize.width(), thumbSize.height(), changedPixels,
          firstThumbMs, thumbP50, thumbP95, withThumbP50, withThumbP95);

    // 鹰眼刷新预算：冷态首刷（主视口已按原比例缓存后第一次缩略图）不得逐图元重绘
    // 导致明显卡顿（旧 scene->render 首刷实测约 21ms），稳态刷新与夹带刷新后的主帧同样有界。
    QVERIFY2(firstThumbMs < 8.0,
             qPrintable(QStringLiteral("鹰眼缩略图首次刷新 %1ms 超出 8ms 预算")
                            .arg(firstThumbMs, 0, 'f', 2)));
    QVERIFY2(thumbP50 < 5.0,
             qPrintable(QStringLiteral("鹰眼缩略图刷新中位数 %1ms 超出 5ms 预算")
                            .arg(thumbP50, 0, 'f', 2)));
    QVERIFY2(withThumbP95 < 33.0,
             qPrintable(QStringLiteral("夹带鹰眼刷新后主视口拖拽帧 p95 %1ms 超出 33ms 预算")
                            .arg(withThumbP95, 0, 'f', 2)));
}

// OP-060A 多分辨率视觉回归：同一流程在 1280×720 / 1920×1080 / 2560×1440 / 3840×2160 视口下
// fitToFlow 后全部节点卡片落在视口内、场景几何不随视口变化、命中测试仍能点中节点、离屏渲染有像素。
void FlowCanvasTest::testCanvasLayoutAcrossResolutions()
{
    const int nodeCount = 24;
    FlowScene scene;
    scene.beginUndoBatch();
    QList<NodeBase *> nodes;
    nodes.reserve(nodeCount);
    for (int i = 0; i < nodeCount; ++i) {
        const qreal x = 100.0 + (i % 6) * 180.0;
        const qreal y = 100.0 + (i / 6) * 120.0;
        NodeBase *node = addDelay(&scene, QPointF(x, y));
        QVERIFY(node);
        nodes.append(node);
    }
    for (int i = 0; i + 1 < nodes.size(); ++i) {
        if (!nodes.at(i)->outputPorts().isEmpty() && !nodes.at(i + 1)->inputPorts().isEmpty())
            scene.createConnection(nodes.at(i)->outputPorts().first(),
                                   nodes.at(i + 1)->inputPorts().first());
    }
    scene.endUndoBatch();

    QList<QRectF> sceneRects;
    for (NodeBase *n : nodes) {
        NodeGraphicsItem *item = scene.getGraphicsItemForNode(n);
        QVERIFY(item);
        sceneRects.append(item->sceneBoundingRect());
    }

    const QList<QSize> sizes = {QSize(1280, 720), QSize(1920, 1080),
                                QSize(2560, 1440), QSize(3840, 2160)};
    for (const QSize &size : sizes) {
        FlowCanvasView view(&scene);
        view.resize(size);
        QCoreApplication::processEvents();
        view.fitToFlow();
        QCoreApplication::processEvents();

        const QRect vp = view.viewport()->rect();
        QVERIFY2(vp.width() > 300 && vp.height() > 200,
                 qPrintable(QStringLiteral("%1×%2 视口尺寸异常").arg(size.width()).arg(size.height())));
        for (int i = 0; i < nodes.size(); ++i) {
            NodeGraphicsItem *item = scene.getGraphicsItemForNode(nodes.at(i));
            QVERIFY(item);
            // 场景几何不随视口分辨率变化
            QCOMPARE(item->sceneBoundingRect(), sceneRects.at(i));
            // 全部节点卡片落在视口内（fitToFlow 后允许 2px 取整误差）
            const QRect mapped = view.mapFromScene(item->sceneBoundingRect()).boundingRect();
            QVERIFY2(vp.adjusted(-2, -2, 2, 2).contains(mapped),
                     qPrintable(QStringLiteral("%1×%2 节点 %3 越出视口：%4,%5 %6×%7")
                                    .arg(size.width()).arg(size.height()).arg(i)
                                    .arg(mapped.x()).arg(mapped.y()).arg(mapped.width()).arg(mapped.height())));
            // 命中测试：节点卡片中心点应命中该节点或其子图元（端口/文本）
            const QPoint vpPoint = view.mapFromScene(item->sceneBoundingRect().center());
            QGraphicsItem *hit = view.itemAt(vpPoint);
            QVERIFY2(hit != nullptr,
                     qPrintable(QStringLiteral("%1×%2 节点 %3 中心未命中任何图元")
                                    .arg(size.width()).arg(size.height()).arg(i)));
            bool belongs = false;
            for (QGraphicsItem *g = hit; g; g = g->parentItem()) {
                if (g == item) {
                    belongs = true;
                    break;
                }
            }
            QVERIFY2(belongs,
                     qPrintable(QStringLiteral("%1×%2 节点 %3 中心命中的不是该节点")
                                    .arg(size.width()).arg(size.height()).arg(i)));
        }

        // 离屏渲染必须产生像素（与帧预算用例同一路径：viewport()->render）
        QImage frameBuffer(vp.size(), QImage::Format_ARGB32_Premultiplied);
        frameBuffer.fill(Qt::transparent);
        {
            QPainter painter(&frameBuffer);
            view.viewport()->render(&painter);
        }
        bool sawNonTransparent = false;
        for (int y = 0; y < frameBuffer.height() && !sawNonTransparent; y += 8) {
            for (int x = 0; x < frameBuffer.width(); x += 8) {
                if (qAlpha(frameBuffer.pixel(x, y)) != 0) {
                    sawNonTransparent = true;
                    break;
                }
            }
        }
        QVERIFY2(sawNonTransparent,
                 qPrintable(QStringLiteral("%1×%2 离屏渲染无像素").arg(size.width()).arg(size.height())));
    }
}

void FlowCanvasTest::dumpCanvasCardsIfRequested()
{
    const QString dumpDir = qEnvironmentVariable("VFP_UI_DUMP_DIR");
    if (dumpDir.isEmpty())
        QSKIP("未请求画布卡片截图");

    QVERIFY(QDir().mkpath(dumpDir));

    FlowScene scene;
    NodeBase *source = scene.createNode(NodeBase::IMAGE_ACQUISITION, QPointF(80.0, 80.0),
                                        QStringLiteral("输出图像"));
    NodeBase *threshold = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(280.0, 80.0),
                                           QStringLiteral("二值化"));
    NodeBase *ocr = scene.createNode(NodeBase::SHAPE_ANALYSIS, QPointF(480.0, 80.0),
                                     QStringLiteral("ONNX深度学习推理"));
    NodeBase *delay = scene.createNode(NodeBase::LOGIC, QPointF(280.0, 220.0),
                                       QStringLiteral("延时"));
    QVERIFY(source && threshold && ocr && delay);

    if (!source->outputPorts().isEmpty() && !threshold->inputPorts().isEmpty())
        scene.createConnection(source->outputPorts().first(), threshold->inputPorts().first(), true);
    if (!threshold->outputPorts().isEmpty() && !delay->inputPorts().isEmpty())
        scene.createConnection(threshold->outputPorts().first(), delay->inputPorts().first(), true);

    if (NodeGraphicsItem *selected = scene.getGraphicsItemForNode(threshold))
        selected->m_selected = true;

    FlowCanvasView view(&scene);
    view.resize(900, 520);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    view.fitToFlow();
    QTest::qWait(50);

    const QString path = dumpDir + QStringLiteral("/u2-canvas-cards.png");
    QVERIFY2(view.grab().save(path), qPrintable(path));
}

QTEST_MAIN(FlowCanvasTest)
#include "flow_canvas_test.moc"
