#include "OverlayRenderer.h"

#include "OpencvUtil.h"
#include "RoiShape.h"

#include <opencv2/imgproc.hpp>

#include <cmath>

namespace OverlayRenderer {

void drawShapes(QPainter &painter, const QVector<OverlayShape> &shapes,
                const QRectF &imageRect, const QSize &imageSize, const QFont &baseFont)
{
    if (shapes.isEmpty() || imageSize.width() <= 0 || imageSize.height() <= 0)
        return;
    const double sx = imageRect.width() / static_cast<double>(imageSize.width());
    const double sy = imageRect.height() / static_cast<double>(imageSize.height());
    auto toView = [&](const QPointF &p) {
        return QPointF(imageRect.x() + p.x() * sx, imageRect.y() + p.y() * sy);
    };
    for (const OverlayShape &s : shapes) {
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

ImageFrame renderFrame(const ImageFrame &image, const QVector<OverlayShape> &shapes)
{
    if (!image.isInitialized())
        return ImageFrame();
    const QImage converted = OpencvUtil::imageToQImage(image);
    if (converted.isNull())
        return ImageFrame();
    QImage canvas = converted.convertToFormat(QImage::Format_RGB32);
    if (!shapes.isEmpty()) {
        QPainter painter(&canvas);
        const QFont baseFont = painter.font();
        drawShapes(painter, shapes, QRectF(0, 0, canvas.width(), canvas.height()),
                   QSize(image.width(), image.height()), baseFont);
        painter.end();
    }
    cv::Mat bgra(canvas.height(), canvas.width(), CV_8UC4, canvas.bits(),
                 static_cast<size_t>(canvas.bytesPerLine()));
    cv::Mat bgr;
    cv::cvtColor(bgra, bgr, cv::COLOR_BGRA2BGR);
    ImageFrame out(bgr.clone());
    out.setFrameInfo(image.frameInfo());
    return out;
}

}   // namespace OverlayRenderer
