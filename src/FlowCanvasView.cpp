#include "FlowCanvasView.h"
#include "ConnectionGraphicsItem.h"
#include "FlowCanvasStyle.h"
#include "NodeBase.h"
#include "NodeGraphicsItem.h"

#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <cmath>

namespace {

/// 鹰眼/适应窗口共用的"整图范围"：优先取图元包围盒，空场景回落到 sceneRect。
QRectF flowBounds(QGraphicsScene *scene)
{
    if (!scene)
        return QRectF();
    const QRectF itemsRect = scene->itemsBoundingRect();
    if (!itemsRect.isNull() && itemsRect.width() > 0.0 && itemsRect.height() > 0.0)
        return itemsRect;
    return scene->sceneRect();
}

} // namespace

QPixmap renderFlowEagleThumbnail(QGraphicsScene *scene, const QRectF &bounds,
                                 const QSize &logicalSize, qreal devicePixelRatio)
{
    if (!scene || logicalSize.isEmpty() || bounds.width() <= 0.0 || bounds.height() <= 0.0)
        return QPixmap();
    const qreal dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    QPixmap pixmap(QSize(qMax(1, qRound(logicalSize.width() * dpr)),
                         qMax(1, qRound(logicalSize.height() * dpr))));
    if (pixmap.isNull())
        return pixmap;
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(FlowCanvasStyle::canvasBackground());

    const qreal scale = qMin(logicalSize.width() / bounds.width(),
                             logicalSize.height() / bounds.height());
    if (scale <= 0.0)
        return pixmap;

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // 与 scene->render(..., Qt::KeepAspectRatio) 相同的等比居中映射
    painter.translate((logicalSize.width() - bounds.width() * scale) * 0.5,
                      (logicalSize.height() - bounds.height() * scale) * 0.5);
    painter.scale(scale, scale);
    painter.translate(-bounds.topLeft());

    const QList<QGraphicsItem *> items = scene->items();
    // 单趟分类：原来两趟全场景遍历各做一次 dynamic_cast；先把要画的东西收进小数组，
    // 再按“先连线、后节点”的顺序绘制（保持叠放语义）。sceneBoundingRect() 等价于
    // mapRectToScene(boundingRect())，但走 Qt 自己的映射缓存。
    struct NodeDraw
    {
        QRectF rect;
        QColor accent;
    };
    QVector<NodeDraw> nodeDraws;
    nodeDraws.reserve(items.size());
    QVector<QPainterPath> edgePaths;
    edgePaths.reserve(items.size());
    for (QGraphicsItem *item : items) {
        if (auto *connItem = dynamic_cast<ConnectionGraphicsItem *>(item)) {
            if (!connItem->path().isEmpty())
                edgePaths.append(connItem->path());
            continue;
        }
        if (auto *nodeItem = dynamic_cast<NodeGraphicsItem *>(item)) {
            NodeBase *node = nodeItem->node();
            if (!node)
                continue;
            nodeDraws.append({nodeItem->sceneBoundingRect(),
                              node->isEnabled() ? FlowCanvasStyle::accentColor(node->type())
                                                : FlowCanvasStyle::disabledColor()});
        }
    }

    // 先画连线（位于节点下方）：复用 ConnectionGraphicsItem 已缓存的三次贝塞尔路径，
    // 使用 cosmetic 画笔保证缩略后仍为 1px 左右可见线宽。
    QPen edgePen(FlowCanvasStyle::edgeColor());
    edgePen.setCosmetic(true);
    edgePen.setWidthF(1.1);
    painter.setPen(edgePen);
    painter.setBrush(Qt::NoBrush);
    for (const QPainterPath &path : edgePaths)
        painter.drawPath(path);

    // 节点仅画中性卡片底色 + 分类强调条（缩略图约 10x6 px/节点，无需文本/图标/边框）；
    // 全部使用 fillRect 关闭抗锯齿，不触发 NodeGraphicsItem 的 paint/设备缓存。
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(Qt::NoPen);
    for (const NodeDraw &draw : nodeDraws) {
        painter.fillRect(draw.rect, FlowCanvasStyle::cardFill());
        const qreal accentWidth = qMax(2.0, 1.4 / scale);
        painter.fillRect(QRectF(draw.rect.left(), draw.rect.top(),
                                qMin(draw.rect.width(), accentWidth), draw.rect.height()),
                         draw.accent);
    }
    return pixmap;
}

/// 鹰眼缩略图：把整张流程缩略绘制，并用橙色框标出主视图当前可见区域。
/// 点击/拖动即把主视图中心移到对应场景位置（只做视图定位，不改场景内容）。
class FlowEagleEye : public QWidget
{
public:
    explicit FlowEagleEye(FlowCanvasView *view)
        : QWidget(view), m_view(view)
    {
        setFixedSize(180, 120);
        setCursor(Qt::PointingHandCursor);
        setToolTip(QStringLiteral("鹰眼：点击或拖动定位主视图"));
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        m_refreshTimer.setSingleShot(true);
        m_refreshTimer.setInterval(33);   // 最多约 30fps 合并场景变更，避免拖动时每帧全图 render
        QObject::connect(&m_refreshTimer, &QTimer::timeout, this, [this]() {
            m_cacheDirty = true;
            update();
        });
    }

    /// 场景变化时由 FlowCanvasView 调用：置脏并节流刷新（滚动/缩放不重建缩略图）
    void scheduleRefresh()
    {
        m_cacheDirty = true;
        if (isVisible() && !m_refreshTimer.isActive())
            m_refreshTimer.start();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(0, 0, 0, 200));

        QGraphicsScene *scene = m_view->scene();
        const QRectF bounds = flowBounds(scene);
        if (!scene || bounds.isNull() || bounds.width() <= 0.0 || bounds.height() <= 0.0) {
            m_cache = QPixmap();
            m_cacheDirty = true;
            painter.setPen(QColor(0xb0, 0xb0, 0xb0));
            painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("鹰眼"));
            return;
        }

        const QRectF target = QRectF(rect()).adjusted(2, 2, -2, -2);
        const QSize logicalSize(qMax(1, qRound(target.width())),
                                qMax(1, qRound(target.height())));
        if (m_cacheDirty || m_cache.isNull() || m_cacheBounds != bounds
            || m_cacheLogicalSize != logicalSize) {
            renderThumbnail(scene, bounds, logicalSize);
            m_cacheDirty = false;
        }

        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        if (!m_cache.isNull())
            painter.drawPixmap(target.topLeft(), m_cache);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);

        // 当前视口在缩略图中的位置（按 KeepAspectRatio 的等比缩放计算）
        const double scale = qMin(target.width() / bounds.width(), target.height() / bounds.height());
        const double offsetX = target.left() + (target.width() - bounds.width() * scale) * 0.5;
        const double offsetY = target.top() + (target.height() - bounds.height() * scale) * 0.5;
        const QRectF visible = m_view->mapToScene(m_view->viewport()->rect()).boundingRect();
        QRectF visibleRect(offsetX + (visible.left() - bounds.left()) * scale,
                           offsetY + (visible.top() - bounds.top()) * scale,
                           visible.width() * scale, visible.height() * scale);
        visibleRect = visibleRect.intersected(target);
        painter.setPen(QPen(QColor(0xff, 0xa0, 0x2a), 1.5));
        painter.drawRect(visibleRect);

        painter.setPen(QPen(QColor(0x4a, 0x6a, 0x9c), 1));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
    }

    void resizeEvent(QResizeEvent *event) override
    {
        m_cacheDirty = true;
        QWidget::resizeEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        centerOnWidgetPos(event->pos());
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (event->buttons() & Qt::LeftButton)
            centerOnWidgetPos(event->pos());
        event->accept();
    }

private:
    void renderThumbnail(QGraphicsScene *scene, const QRectF &bounds, const QSize &logicalSize)
    {
        // OP-060C：原 scene->render 逐图元完整绘制在 120 节点场景单次约 21ms，
        // 拖动时 33ms 节流刷新会明显抢占主线程；改用不触碰设备缓存的轻量示意渲染。
        const QPixmap pixmap = renderFlowEagleThumbnail(scene, bounds, logicalSize,
                                                        devicePixelRatioF());
        if (pixmap.isNull())
            return;
        m_cache = pixmap;
        m_cacheBounds = bounds;
        m_cacheLogicalSize = logicalSize;
    }

    void centerOnWidgetPos(const QPoint &pos)
    {
        QGraphicsScene *scene = m_view->scene();
        const QRectF bounds = flowBounds(scene);
        if (!scene || bounds.isNull() || bounds.width() <= 0.0 || bounds.height() <= 0.0)
            return;
        const QRectF target = QRectF(rect()).adjusted(2, 2, -2, -2);
        const double scale = qMin(target.width() / bounds.width(), target.height() / bounds.height());
        if (scale <= 0.0)
            return;
        const double offsetX = target.left() + (target.width() - bounds.width() * scale) * 0.5;
        const double offsetY = target.top() + (target.height() - bounds.height() * scale) * 0.5;
        const QPointF scenePos(bounds.left() + (pos.x() - offsetX) / scale,
                               bounds.top() + (pos.y() - offsetY) / scale);
        m_view->centerOn(scenePos);
    }

    FlowCanvasView *m_view = nullptr;
    QPixmap m_cache;
    QRectF m_cacheBounds;
    QSize m_cacheLogicalSize;
    bool m_cacheDirty = true;
    QTimer m_refreshTimer;
};

FlowCanvasView::FlowCanvasView(QGraphicsScene *scene, QWidget *parent)
    : QGraphicsView(scene, parent)
{
    setRenderHint(QPainter::Antialiasing, true);
    // 画布项均为矢量绘制；开启 SmoothPixmapTransform 会让 OP-060C 的图元设备缓存栅格
    // 每帧走双线性过滤（120 节点实测明显变慢）。鹰眼缩略图在自己的画笔上单独开启。
    setRenderHint(QPainter::SmoothPixmapTransform, false);

    // OP-060C：缩放交互期间用旧视口快照做仿射缩放预览；连续缩放会不断重置该单发定时器，
    // 静止 120ms 后丢弃快照并触发一次整帧重绘，保证最终画面清晰且不长期停留在预览层。
    m_zoomPreviewTimer = new QTimer(this);
    m_zoomPreviewTimer->setSingleShot(true);
    m_zoomPreviewTimer->setInterval(120);
    connect(m_zoomPreviewTimer, &QTimer::timeout, this, [this]() {
        m_zoomPreviewActive = false;
        m_zoomPreviewPixmap = QPixmap();
        m_zoomPreviewOldTransform = QTransform();
        viewport()->update();
    });

    setDragMode(QGraphicsView::RubberBandDrag);
    setRubberBandSelectionMode(Qt::IntersectsItemShape);
    setFocusPolicy(Qt::StrongFocus);
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    setResizeAnchor(QGraphicsView::AnchorViewCenter);

    buildControls();

    m_eagle = new FlowEagleEye(this);
    m_eagle->hide();
    // VM 4.4 默认就显示右下角鹰眼缩略图（空场景也保留一块缩略图区域）；
    // 用户仍可通过「鹰眼」按钮隐藏。
    m_eagleBtn->setChecked(true);
    setEagleEyeVisible(true);

    // 视图滚动/缩放后鹰眼方框跟随
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
        if (m_eagle)
            m_eagle->update();
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
        if (m_eagle)
            m_eagle->update();
    });
    if (scene) {
        // 场景变化 → 鹰眼节流刷新（滚动/缩放只重绘缓存缩略图与视口框）
        connect(scene, &QGraphicsScene::changed, this, [this](const QList<QRectF> &) {
            if (m_eagle)
                m_eagle->scheduleRefresh();
        });
    }
}

void FlowCanvasView::buildControls()
{
    m_controls = new QWidget(this);
    m_controls->setObjectName(QStringLiteral("canvasZoomControls"));
    m_controls->setStyleSheet(QStringLiteral(
        "QWidget#canvasZoomControls { background-color: rgba(30,30,33,210);"
        " border: 1px solid #4a6a9c; border-radius: 4px; }"
        "QToolButton { color: #e0e0e0; border: none; padding: 2px 6px; min-width: 20px; }"
        "QToolButton:hover { background-color: #3a3a55; }"
        "QToolButton:checked { color: #ffa02a; }"
        "QLabel { color: #c0c0c0; }"));

    auto *layout = new QHBoxLayout(m_controls);
    layout->setContentsMargins(4, 2, 4, 2);
    layout->setSpacing(2);

    QToolButton *zoomOutBtn = new QToolButton(m_controls);
    zoomOutBtn->setText(QStringLiteral("−"));
    zoomOutBtn->setToolTip(QStringLiteral("缩小"));
    layout->addWidget(zoomOutBtn);
    connect(zoomOutBtn, &QToolButton::clicked, this, [this]() { zoomBy(0.8); });

    m_zoomLabel = new QLabel(QStringLiteral("100%"), m_controls);
    m_zoomLabel->setAlignment(Qt::AlignCenter);
    m_zoomLabel->setMinimumWidth(44);
    layout->addWidget(m_zoomLabel);

    QToolButton *zoomInBtn = new QToolButton(m_controls);
    zoomInBtn->setText(QStringLiteral("＋"));
    zoomInBtn->setToolTip(QStringLiteral("放大"));
    layout->addWidget(zoomInBtn);
    connect(zoomInBtn, &QToolButton::clicked, this, [this]() { zoomBy(1.25); });

    QToolButton *fitBtn = new QToolButton(m_controls);
    fitBtn->setText(QStringLiteral("适应"));
    fitBtn->setToolTip(QStringLiteral("适应窗口"));
    layout->addWidget(fitBtn);
    connect(fitBtn, &QToolButton::clicked, this, [this]() { fitToFlow(); });

    m_eagleBtn = new QToolButton(m_controls);
    m_eagleBtn->setText(QStringLiteral("鹰眼"));
    m_eagleBtn->setToolTip(QStringLiteral("显示/隐藏鹰眼缩略图"));
    m_eagleBtn->setCheckable(true);
    layout->addWidget(m_eagleBtn);
    connect(m_eagleBtn, &QToolButton::toggled, this, [this](bool on) {
        setEagleEyeVisible(on);
    });

    m_controls->adjustSize();

    // P2-4：耗时角标（固定在右下角缩放条上方）
    m_timingLabel = new QLabel(this);
    m_timingLabel->setObjectName(QStringLiteral("canvasTimingLabel"));
    m_timingLabel->setStyleSheet(QStringLiteral(
        "QLabel#canvasTimingLabel { background-color: rgba(30,30,33,200);"
        " color: #d8dee9; border: 1px solid #3a4354; border-radius: 4px;"
        " padding: 3px 8px; font-size: 12px; }"));
    m_timingLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    refreshTimingLabel();
    updateControlsPosition();
}

void FlowCanvasView::refreshTimingLabel()
{
    if (!m_timingLabel)
        return;
    QString text = m_flowElapsedMs >= 0
                       ? QStringLiteral("流程耗时 %1 ms").arg(m_flowElapsedMs)
                       : QStringLiteral("流程耗时 --");
    if (!m_selectedNodeName.isEmpty() && m_selectedNodeElapsedMs >= 0) {
        text += QStringLiteral("  ·  %1  %2 ms").arg(m_selectedNodeName).arg(m_selectedNodeElapsedMs);
    } else {
        text += QStringLiteral("  ·  选中模块 --");
    }
    m_timingLabel->setText(text);
    m_timingLabel->adjustSize();
}

void FlowCanvasView::setFlowElapsedMs(qint64 elapsedMs)
{
    m_flowElapsedMs = elapsedMs;
    refreshTimingLabel();
    updateControlsPosition();
}

void FlowCanvasView::setSelectedNodeElapsed(const QString &nodeName, qint64 elapsedMs)
{
    m_selectedNodeName = nodeName;
    m_selectedNodeElapsedMs = elapsedMs;
    refreshTimingLabel();
    updateControlsPosition();
}

void FlowCanvasView::clearSelectedNodeElapsed()
{
    m_selectedNodeName.clear();
    m_selectedNodeElapsedMs = -1;
    refreshTimingLabel();
    updateControlsPosition();
}

void FlowCanvasView::updateControlsPosition()
{
    if (!m_controls)
        return;
    m_controls->adjustSize();
    const int margin = 12;
    const int x = width() - m_controls->width() - margin;
    const int y = height() - m_controls->height() - margin;
    m_controls->move(qMax(0, x), qMax(0, y));

    int aboveY = y;
    if (m_timingLabel) {
        m_timingLabel->adjustSize();
        aboveY = y - m_timingLabel->height() - 6;
        m_timingLabel->move(qMax(0, width() - m_timingLabel->width() - margin),
                            qMax(0, aboveY));
    }

    if (m_eagle) {
        m_eagle->move(qMax(0, width() - m_eagle->width() - margin),
                      qMax(0, aboveY - m_eagle->height() - 6));
    }
}

void FlowCanvasView::refreshZoomLabel()
{
    const int percent = zoomPercent();
    if (m_zoomLabel)
        m_zoomLabel->setText(QStringLiteral("%1%").arg(percent));
    emit zoomPercentChanged(percent);
}

int FlowCanvasView::zoomPercent() const
{
    return qRound(transform().m11() * 100.0);
}

void FlowCanvasView::setZoomPercent(int percent)
{
    const int clamped = qBound(10, percent, 800);
    const double current = transform().m11();
    if (current <= 0.0)
        return;
    const double factor = (clamped / 100.0) / current;
    if (qAbs(factor - 1.0) < 0.001)
        return;

    // OP-060C：缩放交互首次触发时抓取当前视口快照（此时设备缓存仍按旧比例有效，
    // 开销接近一次普通整帧渲染）；同一轮连续缩放沿用该快照，只做仿射缩放绘制。
    if (!m_zoomPreviewActive) {
        QPixmap snapshot = viewport()->grab();
        if (!snapshot.isNull()) {
            m_zoomPreviewPixmap = snapshot;
            m_zoomPreviewOldTransform = viewportTransform();
            m_zoomPreviewActive = true;
        }
    }

    scale(factor, factor);
    refreshZoomLabel();
    if (m_eagle)
        m_eagle->update();
    if (m_zoomPreviewActive && m_zoomPreviewTimer)
        m_zoomPreviewTimer->start(120);
}

void FlowCanvasView::zoomBy(double factor)
{
    if (factor <= 0.0)
        return;
    const int target = qRound(zoomPercent() * factor);
    setZoomPercent(target);
}

void FlowCanvasView::cancelZoomPreview()
{
    if (m_zoomPreviewTimer)
        m_zoomPreviewTimer->stop();
    if (!m_zoomPreviewActive && m_zoomPreviewPixmap.isNull())
        return;
    m_zoomPreviewActive = false;
    m_zoomPreviewPixmap = QPixmap();
    m_zoomPreviewOldTransform = QTransform();
    viewport()->update();
}

void FlowCanvasView::paintEvent(QPaintEvent *event)
{
    // OP-060C：预览生效期间直接用旧视口快照仿射缩放绘制，跳过 QGraphicsView 整帧重绘
    // （设备缓存随视图比例逐帧失效，整帧重绘实测约 48ms）；静止后由定时器恢复整帧绘制。
    if (!m_zoomPreviewActive || m_zoomPreviewPixmap.isNull()) {
        QGraphicsView::paintEvent(event);
        return;
    }

    const QTransform newTransform = viewportTransform();
    const QTransform oldTransform = m_zoomPreviewOldTransform;
    const double oldScale = oldTransform.m11();
    const double newScale = newTransform.m11();
    bool oldInvertible = false;
    const QTransform oldInverse = oldTransform.inverted(&oldInvertible);
    const QSize expectedLogical = m_zoomPreviewPixmap.deviceIndependentSize().toSize();
    if (!oldInvertible || oldScale <= 0.0 || newScale <= 0.0
        || expectedLogical != viewport()->size()) {
        // 防御：变换或视口尺寸异常（例如中途 resize）时回退整帧重绘，不留空白/脏像素
        cancelZoomPreview();
        QGraphicsView::paintEvent(event);
        return;
    }

    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), FlowCanvasStyle::canvasBackground());

    // 旧视口左上角对应的场景点，在新变换下映射到新视口坐标，即为快照贴图的新原点；
    // 缩放比例 ratio = 新比例 / 旧比例，快照整体按其等比放大/缩小。
    const QPointF oldSceneTopLeft = oldInverse.map(QPointF(0.0, 0.0));
    const QPointF newTopLeft = newTransform.map(oldSceneTopLeft);
    const double ratio = newScale / oldScale;

    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.translate(newTopLeft);
    painter.scale(ratio, ratio);
    // drawPixmap(QPointF, QPixmap) 按 pixmap 逻辑尺寸（deviceIndependentSize）绘制，
    // 避免高 DPI 下 source 矩形单位歧义。
    painter.drawPixmap(QPointF(0.0, 0.0), m_zoomPreviewPixmap);
}

void FlowCanvasView::fitToFlow()
{
    cancelZoomPreview();
    QGraphicsScene *sc = scene();
    const QRectF bounds = flowBounds(sc);
    if (bounds.isNull())
        return;
    QRectF padded = bounds.adjusted(-40.0, -40.0, 40.0, 40.0);
    if (padded.width() < 1.0 || padded.height() < 1.0)
        return;
    fitInView(padded, Qt::KeepAspectRatio);
    const int percent = zoomPercent();
    if (percent > 800)
        setZoomPercent(800);
    refreshZoomLabel();
    if (m_eagle)
        m_eagle->update();
}

void FlowCanvasView::setEagleEyeVisible(bool on)
{
    if (!m_eagle)
        return;
    m_eagle->setVisible(on);
    if (m_eagleBtn && m_eagleBtn->isChecked() != on) {
        QSignalBlocker blocker(m_eagleBtn);
        m_eagleBtn->setChecked(on);
    }
    if (on)
        m_eagle->update();
    updateControlsPosition();
}

bool FlowCanvasView::isEagleEyeVisible() const
{
    return m_eagle && m_eagle->isVisible();
}

void FlowCanvasView::wheelEvent(QWheelEvent *event)
{
    // Ctrl + 滚轮 = 缩放（VM 画布习惯）；未按 Ctrl 时保留原生滚动。
    if (event->modifiers() & Qt::ControlModifier) {
        const int delta = event->angleDelta().y();
        if (delta != 0)
            zoomBy(delta > 0 ? 1.15 : 1.0 / 1.15);
        event->accept();
        return;
    }
    QGraphicsView::wheelEvent(event);
}

void FlowCanvasView::resizeEvent(QResizeEvent *event)
{
    // 视口尺寸变化后旧快照不再铺满视口，直接取消预览走整帧重绘
    cancelZoomPreview();
    QGraphicsView::resizeEvent(event);
    updateControlsPosition();
    if (m_eagle)
        m_eagle->update();
}

void FlowCanvasView::scrollContentsBy(int dx, int dy)
{
    QGraphicsView::scrollContentsBy(dx, dy);
    if (m_eagle)
        m_eagle->update();
}
