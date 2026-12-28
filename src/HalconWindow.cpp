#include "HalconWindow.h"
#include "RoiGeometry.h"   // 切片 B 图元族首抽：ROI 手柄命中与拖拽判定（判据见头件）
#include "OpencvUtil.h"
#include "DisplayImageConverter.h"
#include <QResizeEvent>
#include <QDebug>
#include <QPainter>
#include <QImage>
#include <QLineF>
#include <QPolygonF>
#include <QVector>
#include <string>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QFileDialog>
#include <QLabel>
#include <QVBoxLayout>
#include <QApplication>
#include <QSizePolicy>
#include "AppLog.h"


HalconWindow::HalconWindow(QWidget *parent)
    : QWidget(parent)
    , m_qImage(nullptr)
    , m_scaleFactor(1.0)
    , m_fitToWindow(true)
    , m_contextMenu(nullptr)
    , m_fitToWindowAction(nullptr)
    , m_zoomInAction(nullptr)
    , m_zoomOutAction(nullptr)
    , m_saveImageAction(nullptr)
    , m_pixelInfoLabel(nullptr)
    , m_imageOffsetX(0)
    , m_imageOffsetY(0)
    , m_isPanning(false)
{
    setMinimumSize(240, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setObjectName(QStringLiteral("HalconImagePanel"));
    setStyleSheet(QStringLiteral("QWidget#HalconImagePanel { background-color: #1e1e21; border: none; }"));
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);

    // 像素坐标/值提示（左上角）
    m_pixelInfoLabel = new QLabel(this);
    m_pixelInfoLabel->setStyleSheet(
        "QLabel {"
        "  background-color: rgba(0, 0, 0, 180);"
        "  color: white;"
        "  padding: 5px;"
        "  font-family: Consolas;"
        "  font-size: 12px;"
        "  border-radius: 3px;"
        "}"
    );
    m_pixelInfoLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_pixelInfoLabel->setFixedWidth(200);
    m_pixelInfoLabel->setFixedHeight(60);
    m_pixelInfoLabel->move(5, 5);
    m_pixelInfoLabel->raise();
    m_pixelInfoLabel->hide();

    // 缩放比例指示（右上角）
    m_zoomLabel = new QLabel(this);
    m_zoomLabel->setStyleSheet(
        "QLabel {"
        "  background-color: rgba(0, 0, 0, 180);"
        "  color: #80ff80;"
        "  padding: 4px 8px;"
        "  font-family: Consolas;"
        "  font-size: 12px;"
        "  font-weight: bold;"
        "  border-radius: 3px;"
        "}"
    );
    m_zoomLabel->setAlignment(Qt::AlignRight | Qt::AlignTop);
    m_zoomLabel->setFixedWidth(80);
    m_zoomLabel->setFixedHeight(24);
    m_zoomLabel->raise();
    m_zoomLabel->hide();

    // 字幕标签（底部居中）
    m_captionLabel = new QLabel(this);
    m_captionLabel->setStyleSheet(
        "QLabel {"
        "  background-color: rgba(0, 0, 0, 180);"
        "  color: white;"
        "  padding: 5px;"
        "  font-family: Consolas;"
        "  font-size: 12px;"
        "  border-radius: 3px;"
        "}"
    );
    m_captionLabel->setAlignment(Qt::AlignCenter);
    m_captionLabel->setFixedWidth(400);
    m_captionLabel->setFixedHeight(30);
    m_captionLabel->move(5, height() - 35);
    m_captionLabel->raise();
    m_captionLabel->hide();

    // 右键上下文菜单
    m_contextMenu = new QMenu(this);

    m_fitToWindowAction = new QAction("自适应窗口", this);
    m_fitToWindowAction->setCheckable(true);
    m_fitToWindowAction->setChecked(m_fitToWindow);
    connect(m_fitToWindowAction, &QAction::triggered, this, &HalconWindow::onFitToWindow);
    m_contextMenu->addAction(m_fitToWindowAction);

    m_contextMenu->addSeparator();

    m_zoomInAction = new QAction("放大 (滚轮↑)", this);
    connect(m_zoomInAction, &QAction::triggered, this, &HalconWindow::onZoomIn);
    m_contextMenu->addAction(m_zoomInAction);

    m_zoomOutAction = new QAction("缩小 (滚轮↓)", this);
    connect(m_zoomOutAction, &QAction::triggered, this, &HalconWindow::onZoomOut);
    m_contextMenu->addAction(m_zoomOutAction);

    m_contextMenu->addSeparator();

    m_saveImageAction = new QAction("保存图像", this);
    connect(m_saveImageAction, &QAction::triggered, this, &HalconWindow::onSaveImage);
    m_contextMenu->addAction(m_saveImageAction);

    VFP_DEBUG << "HalconWindow created, minimum size set to 100x100";
}

HalconWindow::~HalconWindow()
{
    if (m_qImage) {
        delete m_qImage;
        m_qImage = nullptr;
    }

    if (m_contextMenu) {
        delete m_contextMenu;
        m_contextMenu = nullptr;
    }

    if (m_captionLabel) {
        delete m_captionLabel;
        m_captionLabel = nullptr;
    }
}

QImage HalconWindow::convertImageToQImage(const ImageFrame &image)
{
    if (!image.IsInitialized()) {
        VFP_DEBUG << "Error: Image is not initialized";
        return QImage();
    }
    return OpencvUtil::imageToQImage(image);
}

void HalconWindow::requestImage(const ImageFrame &image, const QString &caption)
{
    if (!image.IsInitialized())
        return;
    const bool hadPending = m_pendingValid;
    m_pendingImage = image;          // 覆盖旧帧：latest wins（被合并的中间帧不做转换，直接丢弃）
    m_pendingCaption = caption;
    m_pendingValid = true;
    // 同一批只排一次兑现：已有待兑现时无需再排（多余的兑现调用会因 pendingValid=false 空转）
    if (!hadPending)
        QMetaObject::invokeMethod(this, &HalconWindow::flushPendingImage, Qt::QueuedConnection);
}

void HalconWindow::flushPendingImage()
{
    if (!m_pendingValid)
        return;
    const ImageFrame image = m_pendingImage;
    const QString caption = m_pendingCaption;
    m_pendingValid = false;
    m_pendingImage = ImageFrame();       // 释放待显示引用，避免长久持有大图
    m_pendingCaption.clear();
    setImage(image, caption);
}

void HalconWindow::setImage(const ImageFrame &image)
{
    setImage(image, "");
}

void HalconWindow::setImage(const ImageFrame &image, const QString &caption)
{
    if (!image.IsInitialized()) {
        VFP_DEBUG << "Error: Image is not initialized";
        return;
    }

    // WS-22：界面线程只保存原始帧引用（cv::Mat 引用计数浅拷贝）并请求后台按显示尺寸转换；
    // 不再在界面线程按原始尺寸转换整图（500 万像素彩色图旧实现 9–10 ms）。
    const QSize newSize(image.width(), image.height());
    const bool sizeChanged = (m_sourceSize != newSize);
    m_sourceImage = image;
    m_sourceSize = newSize;
    ++m_imageGeneration;
    m_fullRequested = false;
    if (m_qImage) {
        delete m_qImage;
        m_qImage = nullptr;
    }
    m_previewImage = QImage();
    m_previewScale = 0.0;

    normalizeCrosshairPositions();   // 辅助线按像素定位：首帧居中，越界夹紧

    // 首次显示或图像尺寸变化时自动适应，否则保持用户的缩放/平移状态
    if (m_fitToWindow || sizeChanged) {
        fitToWindowSize();
        m_fitToWindow = true;
        m_fitToWindowAction->setChecked(true);
        // 尺寸变化时复位平移
        m_imageOffsetX = 0;
        m_imageOffsetY = 0;
    }
    // 否则保持用户当前的缩放和平移状态不变

    // 设置字幕
    setCaption(caption);

    m_pixelInfoLabel->hide();
    updateZoomLabel();
    schedulePreview();
    update();
    emit displayContentChanged();   // P2-5：通知双画面副视图同步
}

QSize HalconWindow::imageSize() const
{
    if (!m_sourceSize.isEmpty())
        return m_sourceSize;
    if (m_qImage)
        return m_qImage->size();
    return QSize();
}

void HalconWindow::schedulePreview()
{
    if (!m_sourceImage.isInitialized() || m_sourceSize.isEmpty())
        return;
    const qreal dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
    QSize target(qRound(width() * dpr), qRound(height() * dpr));
    if (target.width() < 1 || target.height() < 1)
        target = QSize(1, 1);
    // 小图（≤ 1MP）同步转换：耗时在 1 ms 量级，对话框/测试拿图即可用；
    // 大图（如 500 万像素彩色）交给后台线程按显示尺寸转换，界面线程不按原始尺寸转换。
    constexpr qint64 kSyncPreviewPixels = 1000000;
    if (qint64(m_sourceSize.width()) * qint64(m_sourceSize.height()) <= kSyncPreviewPixels) {
        const QImage preview = OpencvUtil::imageToDisplayQImage(m_sourceImage, target);
        if (!preview.isNull()) {
            m_previewImage = preview;
            m_previewImage.setDevicePixelRatio(dpr);
            m_previewScale = double(preview.width()) / double(m_sourceSize.width());
        }
        return;
    }
    const quint64 generation = m_imageGeneration;
    DisplayImageConverter::instance().requestPreview(
        this, generation, m_sourceImage, target,
        [this](quint64 gen, const QImage &preview) { applyDisplayPreview(gen, preview); });
}

void HalconWindow::requestFullResolution()
{
    if (m_qImage || m_fullRequested || !m_sourceImage.isInitialized())
        return;
    if (!m_previewImage.isNull() && m_previewImage.size() == m_sourceSize)
        return;   // 预览已是原始像素（小图/原尺寸），无需再转换
    m_fullRequested = true;
    const quint64 generation = m_imageGeneration;
    DisplayImageConverter::instance().requestFull(
        this, generation, m_sourceImage,
        [this](quint64 gen, const QImage &full) { applyFullImage(gen, full); });
}

QImage *HalconWindow::ensureFullImage() const
{
    if (m_qImage)
        return m_qImage;
    if (m_sourceImage.isInitialized()) {
        const QImage full = OpencvUtil::imageToQImage(m_sourceImage);
        if (!full.isNull())
            m_qImage = new QImage(full);
    }
    return m_qImage;
}

void HalconWindow::applyDisplayPreview(quint64 generation, const QImage &preview)
{
    if (generation != m_imageGeneration || preview.isNull())
        return;
    m_previewImage = preview;
    m_previewImage.setDevicePixelRatio(devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0);
    m_previewScale = m_sourceSize.width() > 0
                         ? double(preview.width()) / double(m_sourceSize.width())
                         : 0.0;
    update();
    emit displayContentChanged();
}

void HalconWindow::applyFullImage(quint64 generation, const QImage &full)
{
    if (generation != m_imageGeneration || full.isNull())
        return;
    if (m_qImage)
        delete m_qImage;
    m_qImage = new QImage(full);
    update();
    emit displayContentChanged();
}

QImage HalconWindow::currentQImage() const
{
    if (m_qImage)
        return *m_qImage;
    if (!m_previewImage.isNull() && m_previewImage.size() == m_sourceSize)
        return m_previewImage;   // 预览就是原尺寸（小图）：直接返回原始像素
    QImage *full = ensureFullImage();
    return full ? *full : QImage();
}

void HalconWindow::setOverlay(const QVector<OverlayShape> &shapes)
{
    m_overlay = shapes;
    update();
    emit displayContentChanged();   // P2-5：叠加变化同样算画面内容变化
}

void HalconWindow::clearOverlay()
{
    m_overlay.clear();
    update();
    emit displayContentChanged();
}

void HalconWindow::setImageOverlays(const QVector<ImageFrame> &images)
{
    m_imageOverlays.clear();
    for (const ImageFrame &image : images) {
        if (!image.IsInitialized())
            continue;
        const QImage converted = convertImageToQImage(image);
        if (!converted.isNull())
            m_imageOverlays.append(converted);
    }
    update();
    emit displayContentChanged();
}

void HalconWindow::clearImageOverlays()
{
    if (m_imageOverlays.isEmpty())
        return;
    m_imageOverlays.clear();
    update();
    emit displayContentChanged();
}

void HalconWindow::setImageOverlayOpacity(int percent)
{
    const int clamped = qBound(0, percent, 100);
    if (clamped == m_imageOverlayOpacity)
        return;
    m_imageOverlayOpacity = clamped;
    update();
}

void HalconWindow::setCaption(const QString &caption)
{
    if (m_captionLabel) {
        if (!caption.isEmpty()) {
            m_captionLabel->setText(caption);
            m_captionLabel->move(5, height() - 35);
            m_captionLabel->show();
        } else {
            m_captionLabel->hide();
        }
    }
}

void HalconWindow::clear()
{
    if (m_qImage) {
        delete m_qImage;
        m_qImage = nullptr;
    }
    m_sourceImage.clear();
    m_sourceSize = QSize();
    m_previewImage = QImage();
    m_previewScale = 0.0;
    ++m_imageGeneration;
    m_fullRequested = false;
    m_overlay.clear();
    m_imageOverlays.clear();
    m_scaleFactor = 1.0;
    m_imageOffsetX = 0;
    m_imageOffsetY = 0;
    m_fitToWindow = true;
    m_pixelInfoLabel->hide();
    m_zoomLabel->hide();
    update();
    emit displayContentChanged();   // P2-5：清空画面后副视图同步清空
}

void HalconWindow::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);

    VFP_DEBUG << "HalconWindow::resizeEvent called, new size:" << event->size();

    if (m_fitToWindow && hasImage()) {
        fitToWindowSize();
        // WS-22：控件变大后预览分辨率可能不够，按新尺寸重新请求（后台转换，旧预览先用着）
        if (m_previewScale + 1e-6 < m_scaleFactor && m_sourceImage.isInitialized())
            schedulePreview();
    }
}

void HalconWindow::paintEvent(QPaintEvent *event)
{
    QWidget::paintEvent(event);

    // 空态：VM 4.4 图像区同款透明棋盘格（实测 10px 格、#2d2d2d / #3c3c3c）。
    // 有图时保持原有绘制路径不变；空态棋盘格只提示“当前无图像”，不影响缩放/叠加。
    if (!hasImage()) {
        QPainter painter(this);
        constexpr int kCell = 10;
        const QColor baseColor(0x2d, 0x2d, 0x2d);
        const QColor alternateColor(0x3c, 0x3c, 0x3c);
        painter.fillRect(rect(), baseColor);
        for (int y = 0; y < height(); y += kCell) {
            const int startX = ((y / kCell) & 1) ? kCell : 0;   // 奇数行错开一格形成棋盘
            for (int x = startX; x < width(); x += kCell * 2)
                painter.fillRect(x, y, kCell, kCell, alternateColor);
        }
        painter.setPen(QColor(0xb8, 0xbd, 0xc7));
        QFont hintFont = painter.font();
        hintFont.setPointSizeF(11.0);
        painter.setFont(hintFont);
        painter.drawText(rect().adjusted(8, 8, -8, -8),
                         Qt::AlignCenter | Qt::TextWordWrap,
                         tr("当前无图像\n执行流程或选择已出图的算子后在这里显示"));
        return;
    } else {
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);

        const QSize imgSize = imageSize();
        int imageWidth = imgSize.width() * m_scaleFactor;
        int imageHeight = imgSize.height() * m_scaleFactor;

        // 在自适应模式下强制居中
        if (m_fitToWindow) {
            m_imageOffsetX = (std::max)(0, (width() - imageWidth) / 2);
            m_imageOffsetY = (std::max)(0, (height() - imageHeight) / 2);
        }

        // WS-22：预览分辨率够用就画后台按显示尺寸转换好的预览（界面线程只贴图）；
        // 放大超过预览分辨率时画全分辨率原图（后台转换，未就绪先用预览顶上并触发转换）。
        // 判据用逻辑尺寸比较（预览按控件设备像素生成，取整误差 1px 内视为够用）。
        const QSize previewLogical = m_previewImage.deviceIndependentSize().toSize();
        const bool previewSufficient = !m_previewImage.isNull()
                                       && (m_previewImage.size() == imgSize
                                           || (previewLogical.width() + 1 >= imageWidth
                                               && previewLogical.height() + 1 >= imageHeight));
        const QImage *drawImage = nullptr;
        if (previewSufficient) {
            drawImage = &m_previewImage;
        } else if (m_qImage && !m_qImage->isNull()) {
            drawImage = m_qImage;
        } else if (!m_previewImage.isNull()) {
            drawImage = &m_previewImage;
            if (m_fitToWindow)
                schedulePreview();   // 控件变大导致预览不够：按新尺寸重转预览，不为此转全分辨率
            else
                requestFullResolution();   // 放大查看：后台转换全分辨率原图
        } else if (!m_fitToWindow) {
            requestFullResolution();
        }
        // 预览尚未就绪（后台转换中）：先不画图，等预览到达后 update()；不为此提前转换全分辨率。
        if (drawImage) {
            const QSize logical = drawImage->deviceIndependentSize().toSize();
            if (logical == QSize(imageWidth, imageHeight))
                painter.drawImage(QPoint(m_imageOffsetX, m_imageOffsetY), *drawImage);
            else
                painter.drawImage(QRect(m_imageOffsetX, m_imageOffsetY, imageWidth, imageHeight),
                                  *drawImage);
        }

        // 多选图像叠加（实装 4.4）：按配置透明度叠画在 base 图上
        if (!m_imageOverlays.isEmpty()) {
            painter.setOpacity(qBound(0, m_imageOverlayOpacity, 100) / 100.0);
            for (const QImage &overlay : m_imageOverlays) {
                painter.drawImage(QRect(m_imageOffsetX, m_imageOffsetY, imageWidth, imageHeight),
                                  overlay);
            }
            painter.setOpacity(1.0);
        }

        // 十字辅助线（两条独立：像素坐标/线宽/颜色/锁定，实装 4.4 口径）
        for (const CrosshairConfig &cfg : m_crosshairConfigs) {
            if (!cfg.visible)
                continue;
            const QPointF p = crosshairViewPos(cfg);
            if (p.x() < 0)
                continue;
            painter.setPen(QPen(cfg.color, qMax(1, cfg.thickness), Qt::SolidLine));
            painter.drawLine(QPointF(p.x(), m_imageOffsetY),
                             QPointF(p.x(), m_imageOffsetY + imageHeight));
            painter.drawLine(QPointF(m_imageOffsetX, p.y()),
                             QPointF(m_imageOffsetX + imageWidth, p.y()));
        }

        // 结果叠加层（测量线/圆/点/标注，图像坐标系 → 视图坐标系）
        if (!m_overlay.isEmpty()) {
            const double sx = imageWidth / static_cast<double>(imgSize.width());
            const double sy = imageHeight / static_cast<double>(imgSize.height());
            auto toView = [&](const QPointF &p) {
                return QPointF(m_imageOffsetX + p.x() * sx, m_imageOffsetY + p.y() * sy);
            };
            const QRectF imageRect(m_imageOffsetX, m_imageOffsetY, imageWidth, imageHeight);
            const QFont baseFont = painter.font();
            for (const OverlayShape &s : m_overlay) {
                // VM「结果显示」样式：每个图元独立的不透明度 / 线宽 / 字号（2026-11-06）
                painter.setOpacity(qBound(0, s.opacity, 100) / 100.0);
                if (s.fontSize > 0) {
                    QFont f = baseFont;
                    f.setPixelSize(s.fontSize);
                    painter.setFont(f);
                } else {
                    painter.setFont(baseFont);
                }
                painter.setPen(QPen(s.color, qMax(1, s.lineWidth)));
                switch (s.type) {
                case OverlayShape::Type::Line:
                    painter.drawLine(toView(s.p1), toView(s.p2));
                    break;
                case OverlayShape::Type::Circle: {
                    const QPointF c = toView(s.p1);
                    const double r = s.radius > 0 ? s.radius * sx
                                                  : std::hypot((s.p2.x() - s.p1.x()) * sx,
                                                               (s.p2.y() - s.p1.y()) * sy);
                    painter.drawEllipse(c, r, r);
                    break;
                }
                case OverlayShape::Type::Point: {
                    const QPointF c = toView(s.p1);
                    painter.drawLine(c.x() - 8, c.y(), c.x() + 8, c.y());
                    painter.drawLine(c.x(), c.y() - 8, c.x(), c.y() + 8);
                    if (!s.text.isEmpty()) {
                        painter.setPen(QPen(s.color, 1));
                        painter.drawText(QPointF(c.x() + 10, c.y() - 8), s.text);
                    }
                    break;
                }
                case OverlayShape::Type::Points: {
                    for (const QPointF &p : s.points) {
                        const QPointF c = toView(p);
                        painter.drawLine(c.x() - 4, c.y(), c.x() + 4, c.y());
                        painter.drawLine(c.x(), c.y() - 4, c.x(), c.y() + 4);
                    }
                    break;
                }
                case OverlayShape::Type::Text: {
                    painter.setPen(QPen(s.color, 1));
                    // 四角锚点（VM「结果显示 → 文本显示」的位置选项）：文字固定贴在显示图像角上；
                    // -1 = 旧口径（跟随 p1），保持既有标注（缺陷面积/边对宽度…）的位置不变。
                    if (s.textPosition >= 0 && s.textPosition <= 3) {
                        const Qt::Alignment align =
                            ((s.textPosition & 1) ? Qt::AlignRight : Qt::AlignLeft)
                            | ((s.textPosition >= 2) ? Qt::AlignBottom : Qt::AlignTop);
                        painter.drawText(imageRect.adjusted(8, 6, -8, -6),
                                         align | Qt::TextWordWrap, s.text);
                    } else {
                        painter.drawText(toView(s.p1), s.text);
                    }
                    break;
                }
                case OverlayShape::Type::RotatedRect: {
                    RoiShape rs;
                    rs.type = RoiType::RotatedRect;
                    rs.p1 = s.p1;
                    rs.width = s.width;
                    rs.height = s.height;
                    rs.angleDeg = s.angleDeg;
                    const auto corners = rotatedRectCorners(rs);
                    if (corners.size() == 4) {
                        QPolygonF poly;
                        for (const QPointF &p : corners)
                            poly.append(toView(p));
                        painter.drawPolygon(poly);
                    }
                    if (!s.text.isEmpty()) {
                        painter.setPen(QPen(s.color, 1));
                        painter.drawText(toView(s.p1) + QPointF(8, -8), s.text);
                    }
                    break;
                }
                }
            }
            // 图元样式只作用于叠加层，后续掩膜/ROI 仍用默认字体与全不透明
            painter.setFont(baseFont);
            painter.setOpacity(1.0);
        }

        // 掩膜覆盖层（排除区半透明品红）
        drawMaskOverlay(painter);

        // ROI 覆盖层
        drawRoiOverlay(painter);
    }
}

void HalconWindow::wheelEvent(QWheelEvent *event)
{
    if (!hasImage()) {
        return;
    }

    double delta = event->angleDelta().y() > 0 ? 1.15 : (1.0 / 1.15);
    updateScaleFactor(delta, event->position().toPoint());
}

void HalconWindow::mousePressEvent(QMouseEvent *event)
{
    if (m_maskEditable) {
        if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
            m_maskPainting = true;
            m_maskPaintKeep = (event->button() == Qt::LeftButton);
            paintMaskAt(event->pos(), m_maskPaintKeep);
            return;
        }
    }

    // 辅助线拖动：非 ROI/掩膜编辑态下，左键落在交叉点附近即进入拖动
    if (!m_maskEditable && !roiInteractionActive() && event->button() == Qt::LeftButton) {
        const int hit = hitTestCrosshair(event->pos());
        if (hit >= 0) {
            m_dragCrosshair = hit;
            setCursor(Qt::ClosedHandCursor);
            return;
        }
    }

    if (roiInteractionActive() && event->button() == Qt::RightButton) {
        m_roiDrawing = false;
        m_activeHandle = RoiHandle::None;
        m_roiDraft = RoiShape();
        update();
        emit roiEditCanceled();
        return;
    }

    if (roiInteractionActive() && event->button() == Qt::LeftButton
        && m_roiShape.type != RoiType::None) {
        const RoiHandle hit = hitTestRoiHandle(event->pos());
        if (hit != RoiHandle::None) {
            QPointF imgPos;
            imagePosFromWidget(event->pos(), imgPos);
            m_activeHandle = hit;
            m_handleStartShape = m_roiShape;
            m_handleStartImg = imgPos;
            setCursor(Qt::SizeAllCursor);
            return;
        }
    }

    // ROI 绘制模式优先
    if (m_roiEditable) {
        if (event->button() == Qt::LeftButton) {
            QPointF imgPos;
            if (!imagePosFromWidget(event->pos(), imgPos)) {
                return;
            }
            if (m_roiType == RoiType::Point) {
                // 点：单击即完成
                m_roiShape = RoiShape();
                m_roiShape.type = RoiType::Point;
                m_roiShape.p1 = imgPos;
                m_roiDrawing = false;
                emit roiEdited(m_roiShape);
                update();
                return;
            }
            if (m_roiType == RoiType::Polygon && m_roiFreehand) {
                // 自由绘制：按下即开始，拖动连续取点，松手收笔
                m_roiDraft = RoiShape();
                m_roiDraft.type = RoiType::Polygon;
                m_roiDraft.points.append(imgPos);
                m_roiDrawing = true;
                update();
                return;
            }
            if (m_roiType == RoiType::Polygon) {
                // 多边形：每次单击追加顶点；点回起点（或双击）收笔。
                // 历史缺陷：mouseReleaseEvent 里无条件 finalizeRoi()，第一个顶点一松手就被
                // 当成"画完了"，所以永远画不出第二个点（现场表现为"多边形画不出来"）。
                if (!m_roiDrawing) {
                    m_roiDraft = RoiShape();
                    m_roiDraft.type = RoiType::Polygon;
                    m_roiDrawing = true;
                }
                const bool nearFirst =
                    m_roiDraft.points.size() >= 3
                    && QLineF(m_roiDraft.points.first(), imgPos).length() <= 8.0 / qMax(1e-6, m_scaleFactor);
                if (nearFirst) {
                    finalizeRoi();
                    return;
                }
                if (m_roiDraft.points.isEmpty()
                    || QLineF(m_roiDraft.points.last(), imgPos).length() > 0.5) {
                    m_roiDraft.points.append(imgPos);
                }
                m_roiHoverImg = imgPos;
                m_roiHoverValid = true;
                update();
                return;
            }
            // 矩形/圆/线：按下开始绘制
            m_roiDrawing = true;
            m_roiDraft = RoiShape();
            m_roiDraft.type = m_roiType;
            m_roiDraft.p1 = imgPos;
            m_roiDraft.p2 = imgPos;
            setCursor(Qt::CrossCursor);
            update();
            return;
        }
    }

    // 魔术棒取点：非绘制/非掩膜状态下，左键单击把图像坐标抛给上层
    if (event->button() == Qt::LeftButton && !m_roiEditable && !m_maskEditable) {
        QPointF imgPos;
        if (imagePosFromWidget(event->pos(), imgPos))
            emit imageClicked(imgPos);
    }

    if (event->button() == Qt::RightButton) {
        m_fitToWindowAction->setChecked(m_fitToWindow);
        m_contextMenu->exec(event->globalPos());
    } else if (event->button() == Qt::LeftButton) {
        // 开始拖拽平移（仅在非自适应模式下）
        if (!m_fitToWindow && hasImage()) {
            m_isPanning = true;
            m_panStartPos = event->pos();
            m_panStartOffsetX = m_imageOffsetX;
            m_panStartOffsetY = m_imageOffsetY;
            setCursor(Qt::ClosedHandCursor);
        }
    }
}

void HalconWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_maskEditable && m_maskPainting) {
        paintMaskAt(event->pos(), m_maskPaintKeep);
        return;
    }

    // 拖辅助线：交叉点跟随光标（像素坐标，越界夹紧）
    if (m_dragCrosshair >= 0) {
        QPointF imgPos;
        if (hasImage() && imagePosFromWidget(event->pos(), imgPos)) {
            CrosshairConfig &cfg = m_crosshairConfigs[m_dragCrosshair];
            cfg.x = qBound(0.0, imgPos.x(), double(imageSize().width() - 1));
            cfg.y = qBound(0.0, imgPos.y(), double(imageSize().height() - 1));
            update();
            emit crosshairConfigsChanged();
        }
        return;
    }

    if (m_activeHandle != RoiHandle::None) {
        QPointF imgPos;
        if (imagePosFromWidget(event->pos(), imgPos)) {
            applyHandleDrag(imgPos);
            update();
        }
        return;
    }

    if (m_roiFreehand && m_roiDrawing) {
        QPointF imgPos;
        if (imagePosFromWidget(event->pos(), imgPos)) {
            const double step = 2.0 / qMax(1e-6, m_scaleFactor);
            if (m_roiDraft.points.isEmpty()
                || QLineF(m_roiDraft.points.last(), imgPos).length() > step) {
                m_roiDraft.points.append(imgPos);
                update();
            }
        }
        return;
    }

    if (roiInteractionActive() && m_roiShape.type != RoiType::None && !m_roiDrawing) {
        const RoiHandle hit = hitTestRoiHandle(event->pos());
        if (hit == RoiHandle::Rotate)
            setCursor(Qt::SizeHorCursor);
        else if (hit != RoiHandle::None)
            setCursor(Qt::SizeAllCursor);
        else if (m_roiEditable)
            setCursor(Qt::CrossCursor);
        else
            setCursor(Qt::ArrowCursor);
    }

    if (m_roiEditable && m_roiDrawing) {
        QPointF imgPos;
        if (imagePosFromWidget(event->pos(), imgPos)) {
            if (m_roiDraft.type == RoiType::Polygon) {
                // 多边形：橡皮筋跟随光标（不写入顶点，收笔时才提交）
                m_roiHoverImg = imgPos;
                m_roiHoverValid = true;
            } else {
                m_roiDraft.p2 = imgPos;
            }
            update();
        }
        return;
    }

    if (m_isPanning) {
        // 拖拽平移
        QPoint delta = event->pos() - m_panStartPos;
        m_imageOffsetX = m_panStartOffsetX + delta.x();
        m_imageOffsetY = m_panStartOffsetY + delta.y();
        m_fitToWindow = false;
        m_fitToWindowAction->setChecked(false);
        m_pixelInfoLabel->hide();
        update();
        return;
    }

    if (hasImage()) {
        updatePixelInfo(event->pos());
    }
    QWidget::mouseMoveEvent(event);
}

void HalconWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_maskEditable && m_maskPainting
        && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)) {
        m_maskPainting = false;
        emit maskEdited();
        return;
    }

    if (m_dragCrosshair >= 0 && event->button() == Qt::LeftButton) {
        m_dragCrosshair = -1;
        setCursor(Qt::CrossCursor);
        update();
        return;
    }

    if (m_activeHandle != RoiHandle::None && event->button() == Qt::LeftButton) {
        m_activeHandle = RoiHandle::None;
        emit roiHandleEdited(m_roiShape);
        setCursor(Qt::CrossCursor);
        update();
        return;
    }

    if (m_roiEditable && m_roiDrawing && event->button() == Qt::LeftButton) {
        // 多边形是"多次单击"图元：松手只是完成一个顶点，收笔靠双击/点回起点。
        // 自由绘制例外：松手即收笔。
        if (!m_roiFreehand
            && (m_roiType == RoiType::Polygon || m_roiDraft.type == RoiType::Polygon))
            return;
        finalizeRoi();
        return;
    }

    if (event->button() == Qt::LeftButton && m_isPanning) {
        m_isPanning = false;
        setCursor(Qt::CrossCursor);
    }
}

void HalconWindow::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (m_roiEditable && m_roiType == RoiType::Polygon && m_roiDrawing
        && event->button() == Qt::LeftButton) {
        // 双击完成多边形
        finalizeRoi();
        return;
    }
    if (event->button() == Qt::LeftButton && hasImage()) {
        // 双击恢复自适应窗口
        m_fitToWindow = true;
        fitToWindowSize();
        m_imageOffsetX = 0;
        m_imageOffsetY = 0;
        m_fitToWindowAction->setChecked(true);
        updateZoomLabel();
        update();
    }
}

void HalconWindow::onFitToWindow()
{
    if (!hasImage()) {
        return;
    }

    m_fitToWindow = !m_fitToWindow;
    m_fitToWindowAction->setChecked(m_fitToWindow);
    
    if (m_fitToWindow) {
        fitToWindowSize();
        m_imageOffsetX = 0;
        m_imageOffsetY = 0;
    } else {
        m_scaleFactor = 1.0;
    }
    
    updateZoomLabel();
    update();
}

void HalconWindow::onZoomIn()
{
    if (!hasImage()) return;
    updateScaleFactor(1.5);
}

void HalconWindow::onZoomOut()
{
    if (!hasImage()) return;
    updateScaleFactor(1.0 / 1.5);
}

void HalconWindow::onSaveImage()
{
    const QImage image = currentQImage();
    if (image.isNull()) {
        VFP_DEBUG << "No image to save";
        return;
    }

    QString fileName = QFileDialog::getSaveFileName(
        this,
        "保存图像",
        "",
        "Images (*.png *.bmp *.jpg *.tif)"
    );

    if (!fileName.isEmpty()) {
        if (image.save(fileName)) {
            VFP_DEBUG << "Image saved to:" << fileName;
        } else {
            VFP_DEBUG << "Failed to save image:" << fileName;
        }
    }
}

// ==================== 图像显示工具栏操作 ====================

void HalconWindow::fitToWindow()
{
    if (!hasImage()) return;
    m_fitToWindow = true;
    fitToWindowSize();
    m_imageOffsetX = 0;
    m_imageOffsetY = 0;
    m_fitToWindowAction->setChecked(true);
    updateZoomLabel();
    update();
}

void HalconWindow::zoomIn()
{
    if (!hasImage()) return;
    updateScaleFactor(1.5);
}

void HalconWindow::zoomOut()
{
    if (!hasImage()) return;
    updateScaleFactor(1.0 / 1.5);
}

void HalconWindow::setActualSize()
{
    if (!hasImage()) return;
    m_scaleFactor = 1.0;
    m_fitToWindow = false;
    m_fitToWindowAction->setChecked(false);
    const QSize imgSize = imageSize();
    m_imageOffsetX = (width() - imgSize.width()) / 2;
    m_imageOffsetY = (height() - imgSize.height()) / 2;
    updateZoomLabel();
    update();
}

void HalconWindow::saveImage()
{
    onSaveImage();
}

void HalconWindow::setCrosshairVisible(bool on)
{
    // 工具栏开关 = 全局显隐：两条辅助线一起开关（单条启用在配置窗里设置）
    for (CrosshairConfig &cfg : m_crosshairConfigs)
        cfg.visible = on;
    update();
    emit crosshairConfigsChanged();
}

bool HalconWindow::crosshairVisible() const
{
    for (const CrosshairConfig &cfg : m_crosshairConfigs) {
        if (cfg.visible)
            return true;
    }
    return false;
}

void HalconWindow::setCrosshairConfigs(const QVector<CrosshairConfig> &configs)
{
    m_crosshairConfigs = configs.mid(0, 2);
    while (m_crosshairConfigs.size() < 2)
        m_crosshairConfigs.append(CrosshairConfig());
    normalizeCrosshairPositions();
    update();
    emit crosshairConfigsChanged();
}

void HalconWindow::normalizeCrosshairPositions()
{
    if (!hasImage())
        return;
    const QSize imgSize = imageSize();
    const double maxX = qMax(0, imgSize.width() - 1);
    const double maxY = qMax(0, imgSize.height() - 1);
    for (CrosshairConfig &cfg : m_crosshairConfigs) {
        if (cfg.x < 0.0 || cfg.y < 0.0) {
            cfg.x = maxX / 2.0;
            cfg.y = maxY / 2.0;
        }
        cfg.x = qBound(0.0, cfg.x, maxX);
        cfg.y = qBound(0.0, cfg.y, maxY);
    }
}

QPointF HalconWindow::crosshairViewPos(const CrosshairConfig &config) const
{
    if (!hasImage())
        return QPointF(-1, -1);
    const QSize imgSize = imageSize();
    const double imgW = imgSize.width();
    const double imgH = imgSize.height();
    const double viewW = imgW * m_scaleFactor;
    const double viewH = imgH * m_scaleFactor;
    int offX = m_imageOffsetX;
    int offY = m_imageOffsetY;
    if (m_fitToWindow) {
        offX = (std::max)(0, (width() - qRound(viewW)) / 2);
        offY = (std::max)(0, (height() - qRound(viewH)) / 2);
    }
    const double ix = (config.x < 0.0) ? imgW / 2.0 : config.x;
    const double iy = (config.y < 0.0) ? imgH / 2.0 : config.y;
    return QPointF(offX + ix * (viewW / imgW), offY + iy * (viewH / imgH));
}

int HalconWindow::hitTestCrosshair(const QPoint &widgetPos) const
{
    if (!hasImage())
        return -1;
    for (int i = 0; i < m_crosshairConfigs.size(); ++i) {
        const CrosshairConfig &cfg = m_crosshairConfigs.at(i);
        if (!cfg.visible || cfg.locked)
            continue;
        const QPointF p = crosshairViewPos(cfg);
        if (p.x() < 0)
            continue;
        if (QLineF(QPointF(widgetPos), p).length() <= 10.0)
            return i;
    }
    return -1;
}

void HalconWindow::setQImage(const QImage &image, const QString &caption)
{
    m_pendingValid = false;
    if (image.isNull()) {
        clear();
        return;
    }
    // 首帧或尺寸变化才复位为自适应；尺寸不变时保留用户缩放/平移，
    // 否则双画面副视图每收到一帧都会被拉回适应窗口，"独立缩放"失效。
    const bool sizeChanged = (m_sourceSize != image.size()) || !m_qImage;
    m_sourceImage.clear();
    m_sourceSize = image.size();
    ++m_imageGeneration;
    m_fullRequested = false;
    if (m_qImage)
        delete m_qImage;
    m_qImage = new QImage(image);
    // 预览按当前控件尺寸缩放（全屏查看一次性打开，同步缩放可接受）
    const qreal dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
    QSize target(qRound(width() * dpr), qRound(height() * dpr));
    if (target.width() < 1 || target.height() < 1)
        target = image.size();
    QImage preview = image;
    if (image.width() > target.width() || image.height() > target.height())
        preview = image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    preview.setDevicePixelRatio(dpr);
    m_previewImage = preview;
    m_previewScale = image.width() > 0 ? double(preview.width()) / double(image.width()) : 0.0;
    normalizeCrosshairPositions();   // 辅助线按像素定位：首帧居中，越界夹紧
    if (sizeChanged || m_fitToWindow) {
        m_fitToWindow = true;
        fitToWindowSize();
    }
    if (!caption.isEmpty())
        m_captionLabel->setText(caption);
    update();
    emit displayContentChanged();   // P2-5：通知双画面副视图同步
}

void HalconWindow::updateScaleFactor(double delta, QPoint zoomCenter)
{
    if (!hasImage()) {
        return;
    }

    // 计算缩放前鼠标指向的图像坐标
    double imgXBefore = 0, imgYBefore = 0;
    if (zoomCenter.x() >= 0) {
        imgXBefore = (zoomCenter.x() - m_imageOffsetX) / m_scaleFactor;
        imgYBefore = (zoomCenter.y() - m_imageOffsetY) / m_scaleFactor;
    }

    double newScale = m_scaleFactor * delta;
    if (newScale < 0.05 || newScale > 50.0) {
        return;
    }
    
    m_scaleFactor = newScale;
    m_fitToWindow = false;
    m_fitToWindowAction->setChecked(false);

    // 缩放后调整偏移，使鼠标指向的图像坐标保持不变（缩放跟随光标）
    if (zoomCenter.x() >= 0) {
        m_imageOffsetX = zoomCenter.x() - static_cast<int>(imgXBefore * m_scaleFactor);
        m_imageOffsetY = zoomCenter.y() - static_cast<int>(imgYBefore * m_scaleFactor);
    }

    updateZoomLabel();
    update();
}

void HalconWindow::fitToWindowSize()
{
    if (!hasImage()) {
        return;
    }

    const QSize imgSize = imageSize();
    double scaleX = (double)width() / imgSize.width();
    double scaleY = (double)height() / imgSize.height();
    m_scaleFactor = (std::min)(scaleX, scaleY);

    updateZoomLabel();
}

bool HalconWindow::getImagePixelPos(const QPoint &widgetPos, int &imgX, int &imgY)
{
    if (!hasImage()) {
        return false;
    }
    // 控件 → 图像映射已收进 ROI 交互判定面（与正向 widgetPosFromImage 成对，可脱离 GUI 测）：
    // 越界判定、向零截断与右下夹持语义原样；非正/非有限缩放现在显式拒绝而不是除零。
    const QSize imgSize = imageSize();
    QPointF imgPos;
    if (!RoiGeometry::imagePosFromWidget(widgetPos, m_scaleFactor, m_imageOffsetX,
                                         m_imageOffsetY, imgSize.width(),
                                         imgSize.height(), imgPos)) {
        return false;
    }
    imgX = static_cast<int>(imgPos.x());
    imgY = static_cast<int>(imgPos.y());
    return true;
}

void HalconWindow::updatePixelInfo(const QPoint &pos)
{
    int imgX, imgY;
    
    if (!getImagePixelPos(pos, imgX, imgY)) {
        m_pixelInfoLabel->hide();
        return;
    }

    // WS-22：像素读数直接取原始帧（cv::Mat 单像素 O(1)），不再为悬停读数在界面线程
    // 同步转换整幅全分辨率图（500 万像素彩色图约 10 ms 卡顿）。
    QString info;
    if (m_sourceImage.isInitialized()) {
        const cv::Mat &src = m_sourceImage.mat();
        if (imgX < 0 || imgY < 0 || imgX >= src.cols || imgY >= src.rows) {
            m_pixelInfoLabel->hide();
            return;
        }
        if (src.depth() == CV_8U && src.channels() == 1) {
            info = QString("坐标: (%1, %2)\n灰度: %3")
                       .arg(imgX)
                       .arg(imgY)
                       .arg(int(src.at<uchar>(imgY, imgX)));
        } else if (src.depth() == CV_8U && src.channels() == 3) {
            const cv::Vec3b p = src.at<cv::Vec3b>(imgY, imgX);
            info = QString("坐标: (%1, %2)\nR: %3  G: %4  B: %5")
                       .arg(imgX)
                       .arg(imgY)
                       .arg(int(p[2]))
                       .arg(int(p[1]))
                       .arg(int(p[0]));
        } else if (src.depth() == CV_8U && src.channels() == 4) {
            const cv::Vec4b p = src.at<cv::Vec4b>(imgY, imgX);
            info = QString("坐标: (%1, %2)\nR: %3  G: %4  B: %5")
                       .arg(imgX)
                       .arg(imgY)
                       .arg(int(p[2]))
                       .arg(int(p[1]))
                       .arg(int(p[0]));
        } else if (src.depth() == CV_16U && src.channels() == 1) {
            const int bits = m_sourceImage.validBits();
            const double scale = (bits >= 1 && bits <= 16)
                                     ? 255.0 / double((1u << bits) - 1u)
                                     : 1.0 / 256.0;
            const int gray = qBound(0, qRound(double(src.at<ushort>(imgY, imgX)) * scale), 255);
            info = QString("坐标: (%1, %2)\n灰度: %3").arg(imgX).arg(imgY).arg(gray);
        } else {
            m_pixelInfoLabel->hide();
            return;
        }
    } else {
        QImage *full = m_qImage;
        if (!full || full->isNull() || imgX < 0 || imgY < 0
            || imgX >= full->width() || imgY >= full->height()) {
            m_pixelInfoLabel->hide();
            return;
        }
        const QColor pixelColor = full->pixelColor(imgX, imgY);
        if (full->format() == QImage::Format_Grayscale8) {
            info = QString("坐标: (%1, %2)\n灰度: %3")
                       .arg(imgX)
                       .arg(imgY)
                       .arg(qGray(full->pixel(imgX, imgY)));
        } else {
            info = QString("坐标: (%1, %2)\nR: %3  G: %4  B: %5")
                       .arg(imgX)
                       .arg(imgY)
                       .arg(pixelColor.red())
                       .arg(pixelColor.green())
                       .arg(pixelColor.blue());
        }
    }

    m_pixelInfoLabel->setText(info);
    m_pixelInfoLabel->show();
}

void HalconWindow::updateZoomLabel()
{
    if (!m_zoomLabel) return;
    if (!hasImage()) {
        m_zoomLabel->hide();
        return;
    }

    int percent = static_cast<int>(m_scaleFactor * 100 + 0.5);
    m_zoomLabel->setText(QString("%1%").arg(percent));
    m_zoomLabel->adjustSize();
    m_zoomLabel->move(width() - m_zoomLabel->width() - 10, 10);
    m_zoomLabel->show();
}

// ==================== ROI 交互框架 ====================

void HalconWindow::setRoiEditable(bool editable, RoiType type)
{
    m_roiEditable = editable;
    m_roiType = type;
    m_roiColor = (type == RoiType::Polygon || type == RoiType::Rect) && editable
                     ? QColor(0, 200, 255)   // 绘制中的框统一青色（搜索区域最常见）
                     : m_roiColor;
    m_roiDrawing = false;
    m_activeHandle = RoiHandle::None;
    m_roiDraft = RoiShape();
    m_roiHoverValid = false;
    m_roiFreehand = false;          // 任何一次 setRoiEditable 都回到"单击逐点"模式
    if (editable)
        m_roiHandleEdit = true;
    setCursor(Qt::CrossCursor);
    update();
}

void HalconWindow::setRoiShape(const RoiShape &shape)
{
    m_roiShape = shape;
    if (shape.type != RoiType::None)
        m_roiHandleEdit = true;
    update();
}

void HalconWindow::setRoiFreehand(bool on)
{
    if (on) {
        setRoiEditable(true, RoiType::Polygon);   // 内部会清标志，先调用再置位
        m_roiFreehand = true;
    } else {
        m_roiFreehand = false;
    }
}

void HalconWindow::setRoiColor(const QColor &color)
{
    if (color.isValid())
        m_roiColor = color;
    update();
}

void HalconWindow::clearRoi()
{
    m_roiShape = RoiShape();
    m_roiDraft = RoiShape();
    m_roiDrawing = false;
    m_activeHandle = RoiHandle::None;
    update();
}

void HalconWindow::setRoiHandleEditEnabled(bool on)
{
    m_roiHandleEdit = on;
    if (!on)
        m_activeHandle = RoiHandle::None;
    update();
}

void HalconWindow::setMaskEditable(bool editable)
{
    m_maskEditable = editable;
    m_maskPainting = false;
    if (editable) {
        m_roiEditable = false;
        ensureMaskForCurrentImage();
        setCursor(Qt::CrossCursor);
    }
    update();
}

void HalconWindow::setMaskImage(const QImage &mask)
{
    if (mask.isNull()) {
        m_maskImage = QImage();
    } else {
        m_maskImage = mask.convertToFormat(QImage::Format_Grayscale8);
    }
    update();
}

void HalconWindow::setMaskPaintKeep(bool keep)
{
    m_maskPaintKeep = keep;   // true=涂抹、false=擦除（r19 补全清单第 2 项）
}

void HalconWindow::setMaskBrushRadius(int radius)
{
    m_maskBrushRadius = qBound(2, radius, 80);
}

void HalconWindow::ensureMaskForCurrentImage()
{
    const QSize imgSize = imageSize();
    if (imgSize.isEmpty())
        return;
    if (m_maskImage.isNull() || m_maskImage.size() != imgSize) {
        m_maskImage = QImage(imgSize, QImage::Format_Grayscale8);
        m_maskImage.fill(255);
    }
}

void HalconWindow::paintMaskAt(const QPoint &widgetPos, bool keep)
{
    ensureMaskForCurrentImage();
    if (m_maskImage.isNull())
        return;
    QPointF imgPos;
    if (!imagePosFromWidget(widgetPos, imgPos))
        return;
    QPainter p(&m_maskImage);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(Qt::NoPen);
    p.setBrush(keep ? QColor(255, 255, 255) : QColor(0, 0, 0));
    p.drawEllipse(QPointF(imgPos), m_maskBrushRadius, m_maskBrushRadius);
    update();
}

void HalconWindow::drawMaskOverlay(QPainter &painter)
{
    if (m_maskImage.isNull() || !hasImage())
        return;
    const QSize imgSize = imageSize();
    if (m_maskImage.size() != imgSize)
        return;
    QImage overlay(imgSize, QImage::Format_ARGB32_Premultiplied);
    overlay.fill(Qt::transparent);
    for (int y = 0; y < m_maskImage.height(); ++y) {
        const uchar *src = m_maskImage.constScanLine(y);
        QRgb *dst = reinterpret_cast<QRgb *>(overlay.scanLine(y));
        for (int x = 0; x < m_maskImage.width(); ++x) {
            if (src[x] < 128)
                dst[x] = qRgba(200, 40, 140, 90);
        }
    }
    const int imageWidth = int(imgSize.width() * m_scaleFactor);
    const int imageHeight = int(imgSize.height() * m_scaleFactor);
    painter.drawImage(QRect(m_imageOffsetX, m_imageOffsetY, imageWidth, imageHeight), overlay);
}

QPoint HalconWindow::widgetPosFromImage(const QPointF &imgPos) const
{
    // 图像坐标 → 控件坐标已收进 ROI 交互判定面（切片 B 图元族首抽）：偏移加缩放取整语义原样。
    return RoiGeometry::widgetPosFromImage(imgPos, m_scaleFactor, m_imageOffsetX, m_imageOffsetY);
}

bool HalconWindow::imagePosFromWidget(const QPoint &widgetPos, QPointF &imgPos)
{
    if (!hasImage()) return false;
    int imgX, imgY;
    if (!getImagePixelPos(widgetPos, imgX, imgY))
        return false;
    imgPos = QPointF(imgX, imgY);
    return true;
}

void HalconWindow::setFeaturePoints(const QVector<QPointF> &points)
{
    m_featurePoints = points;
    update();
}

void HalconWindow::drawRoiOverlay(QPainter &painter)
{
    // 先画特征点（绿），再把 ROI 框压在上面：现场要能一眼看出"模板到底用了哪些点"。
    if (!m_featurePoints.isEmpty()) {
        painter.save();
        painter.setPen(QPen(QColor(0, 220, 120), 1));
        for (const QPointF &p : m_featurePoints) {
            const QPoint w = widgetPosFromImage(p);
            if (rect().contains(w))
                painter.drawPoint(w);
        }
        painter.restore();
    }

    QPen pen(m_roiColor, 2);
    pen.setCosmetic(true);
    painter.setPen(pen);

    auto drawShape = [&](const RoiShape &shape, bool closed = false) {
        if (shape.type == RoiType::None) return;
        switch (shape.type) {
        case RoiType::Rect: {
            QPointF tl(qMin(shape.p1.x(), shape.p2.x()), qMin(shape.p1.y(), shape.p2.y()));
            QPointF br(qMax(shape.p1.x(), shape.p2.x()), qMax(shape.p1.y(), shape.p2.y()));
            QPoint tlW = widgetPosFromImage(tl);
            QPoint brW = widgetPosFromImage(br);
            painter.drawRect(QRect(tlW, brW).normalized());
            break;
        }
        case RoiType::Circle: {
            QPointF c = widgetPosFromImage(shape.p1);
            QPointF e = widgetPosFromImage(shape.p2);
            double r = QLineF(c, e).length();
            painter.drawEllipse(c, r, r);
            painter.drawLine(c, e);
            break;
        }
        case RoiType::Line: {
            painter.drawLine(widgetPosFromImage(shape.p1), widgetPosFromImage(shape.p2));
            break;
        }
        case RoiType::Point: {
            QPoint c = widgetPosFromImage(shape.p1);
            painter.drawEllipse(c, 4, 4);
            painter.drawLine(c + QPoint(-6, 0), c + QPoint(6, 0));
            painter.drawLine(c + QPoint(0, -6), c + QPoint(0, 6));
            break;
        }
        case RoiType::Polygon: {
            QPolygonF poly;
            for (const auto &p : shape.points)
                poly.append(widgetPosFromImage(p));
            if (closed && poly.size() >= 3)
                painter.drawPolygon(poly);       // 收笔后闭合（搜索区域是多边形面）
            else if (poly.size() >= 2)
                painter.drawPolyline(poly);      // 绘制中：折线 + 顶点标记
            if (!closed) {
                painter.setBrush(QColor(255, 255, 255));
                for (const QPointF &w : poly)
                    painter.drawEllipse(w, 3, 3);
                painter.setBrush(Qt::NoBrush);
            }
            break;
        }
        case RoiType::RotatedRect: {
            const auto corners = rotatedRectCorners(shape);
            if (corners.size() == 4) {
                QPolygonF poly;
                for (const QPointF &p : corners)
                    poly.append(widgetPosFromImage(p));
                painter.drawPolygon(poly);
            }
            break;
        }
        default:
            break;
        }
    };

    // 草稿（正在绘制）优先，其次已确认 ROI
    if (m_roiDrawing && m_roiDraft.type != RoiType::None) {
        QPen dashedPen(QColor(255, 180, 60), 1, Qt::DashLine);
        dashedPen.setCosmetic(true);
        painter.setPen(dashedPen);
        RoiShape draft = m_roiDraft;
        if (m_roiType == RoiType::RotatedRect && draft.type == RoiType::RotatedRect) {
            draft.width = qAbs(draft.p2.x() - draft.p1.x());
            draft.height = qAbs(draft.p2.y() - draft.p1.y());
            draft.p1 = QPointF((m_roiDraft.p1.x() + m_roiDraft.p2.x()) * 0.5,
                               (m_roiDraft.p1.y() + m_roiDraft.p2.y()) * 0.5);
            draft.angleDeg = 0;
        }
        drawShape(draft, false);
        // 多边形橡皮筋：最后一个顶点 → 光标（否则用户看不到"下一个点会落在哪"）
        if (draft.type == RoiType::Polygon && m_roiHoverValid && !draft.points.isEmpty()) {
            painter.setPen(QPen(QColor(255, 180, 60), 1, Qt::DotLine));
            painter.drawLine(widgetPosFromImage(draft.points.last()),
                             widgetPosFromImage(m_roiHoverImg));
            painter.setPen(dashedPen);
        }
    }
    painter.setPen(pen);
    drawShape(m_roiShape, m_roiShape.type == RoiType::Polygon);
    if (!m_roiDrawing && m_roiShape.type != RoiType::None && roiInteractionActive())
        drawRoiHandles(painter, m_roiShape);
}

void HalconWindow::finalizeRoi()
{
    if (!m_roiDrawing) return;
    RoiShape done = m_roiDraft;
    if (done.type == RoiType::Polygon) {
        // 顶点去重（双击的第二下会重复落在同一点，抖动会留 0.x px 的重复点），
        // 少于 3 个点不提交 —— 1~2 个点交给算法只会得到"多边形无效"。
        QVector<QPointF> pts;
        for (const QPointF &p : done.points) {
            if (pts.isEmpty() || QLineF(pts.last(), p).length() > 1.0)
                pts.append(p);
        }
        if (pts.size() > 1 && QLineF(pts.first(), pts.last()).length() <= 1.0)
            pts.removeLast();
        done.points = pts;
        if (done.points.size() < 3) {
            update();   // 继续收集顶点，不关闭本次绘制
            return;
        }
    }
    if (m_roiType == RoiType::RotatedRect) {
        done.type = RoiType::RotatedRect;
        done.width = qAbs(m_roiDraft.p2.x() - m_roiDraft.p1.x());
        done.height = qAbs(m_roiDraft.p2.y() - m_roiDraft.p1.y());
        done.p1 = QPointF((m_roiDraft.p1.x() + m_roiDraft.p2.x()) * 0.5,
                          (m_roiDraft.p1.y() + m_roiDraft.p2.y()) * 0.5);
        done.p2 = QPointF();
        done.angleDeg = 0;
    }
    m_roiShape = done;
    m_roiDrawing = false;
    m_roiHoverValid = false;
    m_roiHandleEdit = true;
    setCursor(Qt::CrossCursor);
    emit roiEdited(m_roiShape);
    update();
}

void HalconWindow::drawRoiHandles(QPainter &painter, const RoiShape &shape)
{
    QVector<RoiHandle> hs;
    switch (shape.type) {
    case RoiType::Rect:
        hs = {RoiHandle::C0, RoiHandle::C1, RoiHandle::C2, RoiHandle::C3};
        break;
    case RoiType::RotatedRect:
        hs = {RoiHandle::C0, RoiHandle::C1, RoiHandle::C2, RoiHandle::C3, RoiHandle::Rotate};
        break;
    case RoiType::Line:
        hs = {RoiHandle::End1, RoiHandle::End2};
        break;
    case RoiType::Circle:
        hs = {RoiHandle::C0};
        break;
    case RoiType::Point:
        hs = {RoiHandle::C0};
        break;
    default:
        return;
    }

    if (shape.type == RoiType::RotatedRect && shape.width > 1 && shape.height > 1) {
        const double a = qDegreesToRadians(shape.angleDeg);
        const QPoint top = widgetPosFromImage(
            QPointF(shape.p1.x() + std::sin(a) * (shape.height * 0.5),
                    shape.p1.y() - std::cos(a) * (shape.height * 0.5)));
        const QPoint rot = widgetPosFromImage(handleImagePos(shape, RoiHandle::Rotate));
        painter.setPen(QPen(QColor(80, 180, 255), 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(top, rot);
    }

    for (RoiHandle h : hs) {
        const QPoint w = widgetPosFromImage(handleImagePos(shape, h));
        if (h == RoiHandle::Rotate) {
            painter.setPen(QPen(QColor(80, 180, 255), 1));
            painter.setBrush(QColor(80, 180, 255));
            painter.drawEllipse(w, 5, 5);
        } else {
            painter.setPen(QPen(m_roiColor, 1));
            painter.setBrush(QColor(255, 255, 255));
            painter.drawRect(QRect(w.x() - 4, w.y() - 4, 8, 8));
        }
    }
}

QPointF HalconWindow::handleImagePos(const RoiShape &shape, RoiHandle h) const
{
    // 手柄图像坐标已收进 ROI 交互判定面（切片 B 图元族首抽）：纯几何，与原体同帧同序。
    return RoiGeometry::handleImagePos(shape, h);
}

RoiHandle HalconWindow::hitTestRoiHandle(const QPoint &widgetPos) const
{
    // 手柄命中判定已收进 ROI 交互判定面（切片 B 图元族首抽）：纯几何，与原体同帧同序。
    return RoiGeometry::hitTest(m_roiShape, widgetPos, m_scaleFactor, m_imageOffsetX,
                                 m_imageOffsetY, hasImage());
}

void HalconWindow::applyHandleDrag(const QPointF &imgPos)
{
    // 手柄拖拽映射已收进 ROI 交互判定面（切片 B 图元族首抽）：纯几何，与原体同帧同序。
    m_roiShape = RoiGeometry::dragShape(m_handleStartShape, m_activeHandle, imgPos, m_handleStartImg);
}
