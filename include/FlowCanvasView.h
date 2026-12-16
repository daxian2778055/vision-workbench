#pragma once

#include <QGraphicsView>
#include <QPixmap>
#include <QTransform>

class FlowEagleEye;
class QLabel;
class QPaintEvent;
class QTimer;
class QToolButton;
class QWidget;

/// 鹰眼缩略图：把场景轻量渲染到 logicalSize（节点分类色块 + 连线缓存路径描边），
/// 不调用 scene->render 逐图元完整绘制，避免触碰节点设备缓存与主线程卡顿。
QPixmap renderFlowEagleThumbnail(QGraphicsScene *scene, const QRectF &bounds,
                                 const QSize &logicalSize, qreal devicePixelRatio);

/// 流程画布视图（P1-4，对标 VisionMaster 4.4 画布操作）：
/// - Ctrl + 滚轮缩放 / 右下角 −/＋/百分比/适应窗口
/// - 鹰眼：右下角缩略图显示整张流程，点击/拖动定位视图
/// 仅做视图层能力，不改变场景数据与执行语义。
class FlowCanvasView : public QGraphicsView
{
    Q_OBJECT

public:
    explicit FlowCanvasView(QGraphicsScene *scene, QWidget *parent = nullptr);

    /// 让整张流程（含留白）适应视口
    void fitToFlow();
    /// 按倍率缩放（1.0 = 100%），受 10%~800% 限制
    void zoomBy(double factor);
    void setZoomPercent(int percent);
    int zoomPercent() const;

    void setEagleEyeVisible(bool on);
    bool isEagleEyeVisible() const;

    /// P2-4：画布右下角耗时角标（流程耗时 + 当前选中模块耗时）
    void setFlowElapsedMs(qint64 elapsedMs);
    void setSelectedNodeElapsed(const QString &nodeName, qint64 elapsedMs);
    void clearSelectedNodeElapsed();

signals:
    void zoomPercentChanged(int percent);

protected:
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;
    /// OP-060C：交互缩放期间绘制旧视口快照的缩放预览，静止 120ms 后回退整帧重绘。
    void paintEvent(QPaintEvent *event) override;

private:
    void cancelZoomPreview();
    void buildControls();
    void updateControlsPosition();
    void refreshZoomLabel();

    FlowEagleEye *m_eagle = nullptr;
    QWidget *m_controls = nullptr;
    QLabel *m_zoomLabel = nullptr;
    QToolButton *m_eagleBtn = nullptr;
    QLabel *m_timingLabel = nullptr;      ///< P2-4 耗时角标
    QPixmap m_zoomPreviewPixmap;          ///< OP-060C：缩放预览快照（旧视口内容）
    QTransform m_zoomPreviewOldTransform; ///< 快照对应的旧 viewportTransform
    QTimer *m_zoomPreviewTimer = nullptr; ///< 缩放静止计时器，超时丢弃快照整帧重绘
    bool m_zoomPreviewActive = false;
    qint64 m_flowElapsedMs = -1;
    QString m_selectedNodeName;
    qint64 m_selectedNodeElapsedMs = -1;
    void refreshTimingLabel();
};
