#include "RoiGeometry.h"

#include <QStringList>
#include <cmath>
#include <limits>

namespace {

/// 控件坐标分量：非有限/超范围值不得直接 static_cast<int>（C++ 未定义行为）。
/// NaN 落到原点；±Inf 与超范围有限值饱和到 int 边界，保持与截断一致的方向性。
int widgetComponent(double v)
{
    if (std::isnan(v))
        return 0;
    if (v >= double(std::numeric_limits<int>::max()))
        return std::numeric_limits<int>::max();
    if (v <= double(std::numeric_limits<int>::min()))
        return std::numeric_limits<int>::min();
    return static_cast<int>(v);
}

bool finitePoint(const QPointF &p)
{
    return std::isfinite(p.x()) && std::isfinite(p.y());
}

/// 非有限几何（NaN/Inf 端点、宽高、角度）不是可交互/可拖拽的合法 ROI：
/// 必须先拒绝，避免 widgetPosFromImage 的确定化饱和值在原点/边界制造假手柄，
/// 也避免拖拽把 NaN 写进已有有效 ROI。
bool finiteShapeGeometry(const RoiShape &s)
{
    switch (s.type) {
    case RoiType::Rect:
    case RoiType::Line:
    case RoiType::Circle:
        return finitePoint(s.p1) && finitePoint(s.p2);
    case RoiType::Point:
        return finitePoint(s.p1);
    case RoiType::RotatedRect:
        return finitePoint(s.p1) && std::isfinite(s.width) && std::isfinite(s.height)
               && std::isfinite(s.angleDeg);
    default:
        return false;
    }
}

}   // namespace

// ROI 交互判定面（词条切片 B 图元族首抽，从 HalconWindow 抽出）：
// 手柄命中与手柄拖拽两段几何判定，逐式复刻原体（含八像素平方阈值、整体移动逐形状
// 判定、旋转矩形局部坐标、线段投影距离与最小二像素夹持），控件坐标取整语义原样。

RoiHandle RoiGeometry::hitTest(const RoiShape &shape, const QPoint &widgetPos,
                                double scaleFactor, qreal imageOffsetX, qreal imageOffsetY,
                                bool hasImage)
{
    if (shape.type == RoiType::None)
        return RoiHandle::None;
    // 非有限 ROI 几何或缩放退化（0/负/非有限）都不得产生假手柄：
    // 前者会让饱和映射落在原点/边界，后者所有手柄塌到同一点且拖拽会除零。
    if (!finiteShapeGeometry(shape) || !std::isfinite(scaleFactor) || scaleFactor <= 1e-9)
        return RoiHandle::None;

    QVector<RoiHandle> hs;
    switch (shape.type) {
    case RoiType::Rect:
        hs = {RoiHandle::C0, RoiHandle::C1, RoiHandle::C2, RoiHandle::C3};
        break;
    case RoiType::RotatedRect:
        hs = {RoiHandle::Rotate, RoiHandle::C0, RoiHandle::C1, RoiHandle::C2, RoiHandle::C3};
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
        break;
    }

    const double thresh2 = 8.0 * 8.0;
    for (RoiHandle h : hs) {
        const QPoint w = widgetPosFromImage(handleImagePos(shape, h), scaleFactor,
                                             imageOffsetX, imageOffsetY);
        // 先转 double 再相减：w 经饱和守卫可能是 INT_MIN/INT_MAX，int 相减会溢出
        const double dx = double(w.x()) - double(widgetPos.x());
        const double dy = double(w.y()) - double(widgetPos.y());
        if (dx * dx + dy * dy <= thresh2)
            return h;
    }

    if (!hasImage)
        return RoiHandle::None;
    const QPointF img((double(widgetPos.x()) - imageOffsetX) / scaleFactor,
                      (double(widgetPos.y()) - imageOffsetY) / scaleFactor);

    if (shape.type == RoiType::Rect) {
        if (roiAxisAlignedBounds(shape).contains(img))
            return RoiHandle::Move;
    } else if (shape.type == RoiType::RotatedRect && shape.width > 1 && shape.height > 1) {
        const double a = qDegreesToRadians(shape.angleDeg);
        const double c = std::cos(a);
        const double sn = std::sin(a);
        const double dx = img.x() - shape.p1.x();
        const double dy = img.y() - shape.p1.y();
        const double lx = c * dx + sn * dy;
        const double ly = -sn * dx + c * dy;
        if (std::abs(lx) <= shape.width * 0.5 && std::abs(ly) <= shape.height * 0.5)
            return RoiHandle::Move;
    } else if (shape.type == RoiType::Line) {
        const QPoint a = widgetPosFromImage(shape.p1, scaleFactor, imageOffsetX, imageOffsetY);
        const QPoint b = widgetPosFromImage(shape.p2, scaleFactor, imageOffsetX, imageOffsetY);
        // 与手柄判定同理：饱和后的控件端点先转 double，再做向量差避免 int 溢出
        const double ax = double(a.x());
        const double ay = double(a.y());
        const QPointF ab(double(b.x()) - ax, double(b.y()) - ay);
        const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
        if (len2 > 1.0) {
            const QPointF ap(double(widgetPos.x()) - ax, double(widgetPos.y()) - ay);
            const double t = qBound(0.0, (ap.x() * ab.x() + ap.y() * ab.y()) / len2, 1.0);
            const QPointF proj(ax + ab.x() * t, ay + ab.y() * t);
            if (QLineF(QPointF(widgetPos), proj).length() <= 8.0)
                return RoiHandle::Move;
        }
    } else if (shape.type == RoiType::Circle) {
        const double r = QLineF(shape.p1, shape.p2).length();
        if (QLineF(shape.p1, img).length() <= r)
            return RoiHandle::Move;
    }
    return RoiHandle::None;
}

RoiShape RoiGeometry::dragShape(const RoiShape &startShape, RoiHandle handle,
                                 const QPointF &imgPos, const QPointF &startImgPos)
{
    // 非有限输入或非有限起始 ROI 不得把 NaN/Inf 写进几何体：原样返回，保持起态
    if (!finitePoint(imgPos) || !finitePoint(startImgPos)
        || startShape.type == RoiType::None || !finiteShapeGeometry(startShape))
        return startShape;
    const QPointF delta = imgPos - startImgPos;
    RoiShape s = startShape;

    if (s.type == RoiType::Rect) {
        QPointF tl(qMin(s.p1.x(), s.p2.x()), qMin(s.p1.y(), s.p2.y()));
        QPointF br(qMax(s.p1.x(), s.p2.x()), qMax(s.p1.y(), s.p2.y()));
        if (handle == RoiHandle::Move) {
            tl += delta;
            br += delta;
        } else if (handle == RoiHandle::C0) {
            tl = imgPos;
        } else if (handle == RoiHandle::C1) {
            tl.setY(imgPos.y());
            br.setX(imgPos.x());
        } else if (handle == RoiHandle::C2) {
            br = imgPos;
        } else if (handle == RoiHandle::C3) {
            tl.setX(imgPos.x());
            br.setY(imgPos.y());
        }
        if (br.x() < tl.x() + 2.0)
            br.setX(tl.x() + 2.0);
        if (br.y() < tl.y() + 2.0)
            br.setY(tl.y() + 2.0);
        s.p1 = tl;
        s.p2 = br;
    } else if (s.type == RoiType::RotatedRect) {
        if (handle == RoiHandle::Move) {
            s.p1 += delta;
        } else if (handle == RoiHandle::Rotate) {
            s.angleDeg = qRadiansToDegrees(std::atan2(imgPos.x() - s.p1.x(),
                                                      s.p1.y() - imgPos.y()));
        } else if (handle == RoiHandle::C0 || handle == RoiHandle::C1
                   || handle == RoiHandle::C2 || handle == RoiHandle::C3) {
            const int i = int(handle) - int(RoiHandle::C0);
            const auto corners = rotatedRectCorners(s);
            if (corners.size() == 4) {
                const QPointF opp = corners[(i + 2) % 4];
                const double a = qDegreesToRadians(s.angleDeg);
                const double c = std::cos(a);
                const double sn = std::sin(a);
                const QPointF vec = imgPos - opp;
                s.width = qMax(2.0, std::abs(c * vec.x() + sn * vec.y()));
                s.height = qMax(2.0, std::abs(-sn * vec.x() + c * vec.y()));
                s.p1 = (opp + imgPos) * 0.5;
            }
        }
    } else if (s.type == RoiType::Line) {
        if (handle == RoiHandle::End1)
            s.p1 = imgPos;
        else if (handle == RoiHandle::End2)
            s.p2 = imgPos;
        else if (handle == RoiHandle::Move) {
            s.p1 += delta;
            s.p2 += delta;
        }
    } else if (s.type == RoiType::Circle) {
        if (handle == RoiHandle::Move) {
            s.p1 += delta;
            s.p2 += delta;
        } else if (handle == RoiHandle::C0) {
            s.p2 = imgPos;
            // 半径点拖到圆心附近不得塌成零面积（与矩形/旋转矩形的最小 2 像素同原则）：
            // 方向优先取本次拖拽向量，退化时保留原半径方向。
            QPointF d = s.p2 - s.p1;
            double len = std::hypot(d.x(), d.y());
            if (len < 2.0) {
                if (len < 1e-9) {
                    d = startShape.p2 - startShape.p1;
                    len = std::hypot(d.x(), d.y());
                }
                if (len < 1e-9)
                    d = QPointF(1.0, 0.0);
                else
                    d /= len;
                s.p2 = s.p1 + d * 2.0;
            }
        }
    } else if (s.type == RoiType::Point) {
        s.p1 = imgPos;
    }
    return s;
}

QPointF RoiGeometry::handleImagePos(const RoiShape &shape, RoiHandle handle)
{
    if (shape.type == RoiType::Rect) {
        const QRectF r = roiAxisAlignedBounds(shape);
        if (handle == RoiHandle::C0) return r.topLeft();
        if (handle == RoiHandle::C1) return r.topRight();
        if (handle == RoiHandle::C2) return r.bottomRight();
        if (handle == RoiHandle::C3) return r.bottomLeft();
        if (handle == RoiHandle::Move) return r.center();
    } else if (shape.type == RoiType::RotatedRect) {
        const auto c = rotatedRectCorners(shape);
        if (c.size() == 4) {
            if (handle == RoiHandle::C0) return c[0];
            if (handle == RoiHandle::C1) return c[1];
            if (handle == RoiHandle::C2) return c[2];
            if (handle == RoiHandle::C3) return c[3];
        }
        if (handle == RoiHandle::Move) return shape.p1;
        if (handle == RoiHandle::Rotate) {
            const double a = qDegreesToRadians(shape.angleDeg);
            const double lift = shape.height * 0.5 + 28.0;
            return QPointF(shape.p1.x() + std::sin(a) * lift,
                           shape.p1.y() - std::cos(a) * lift);
        }
    } else if (shape.type == RoiType::Line) {
        if (handle == RoiHandle::End1) return shape.p1;
        if (handle == RoiHandle::End2) return shape.p2;
        if (handle == RoiHandle::Move) return (shape.p1 + shape.p2) * 0.5;
    } else if (shape.type == RoiType::Circle) {
        if (handle == RoiHandle::Move) return shape.p1;
        if (handle == RoiHandle::C0) return shape.p2;
    } else if (shape.type == RoiType::Point) {
        if (handle == RoiHandle::Move || handle == RoiHandle::C0) return shape.p1;
    }
    return QPointF();
}

RoiFieldPick RoiGeometry::applyFieldPick(int col, int row, int width, int height, int field,
                                         const QPointF &imagePos)
{
    RoiFieldPick out{col, row, width, height};
    if (!finitePoint(imagePos))
        return out;
    const int x = widgetComponent(imagePos.x() + 0.5);
    const int y = widgetComponent(imagePos.y() + 0.5);
    switch (field) {
    case 0:
        out.col = x;
        break;
    case 1:
        out.row = y;
        break;
    case 2:
        if (x < col) {
            out.width = int(qBound<qint64>(1, qint64(col) - x,
                                           qint64(std::numeric_limits<int>::max())));
            out.col = x;
        } else {
            out.width = int(qBound<qint64>(1, qint64(x) - col,
                                           qint64(std::numeric_limits<int>::max())));
        }
        break;
    default:
        if (y < row) {
            out.height = int(qBound<qint64>(1, qint64(row) - y,
                                            qint64(std::numeric_limits<int>::max())));
            out.row = y;
        } else {
            out.height = int(qBound<qint64>(1, qint64(y) - row,
                                            qint64(std::numeric_limits<int>::max())));
        }
        break;
    }
    return out;
}

QVector<QPointF> parseRoiPolygonText(const QString &text)
{
    QVector<QPointF> pts;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return pts;
    const QStringList items = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    pts.reserve(items.size());
    for (const QString &item : items) {
        const QStringList xy = item.split(QLatin1Char(','));
        if (xy.size() != 2)
            continue;
        bool okX = false;
        bool okY = false;
        const double x = xy.at(0).toDouble(&okX);
        const double y = xy.at(1).toDouble(&okY);
        if (!okX || !okY || !std::isfinite(x) || !std::isfinite(y))
            continue;
        pts.append(QPointF(x, y));
    }
    return pts;
}

QPoint RoiGeometry::widgetPosFromImage(const QPointF &imgPos, double scaleFactor,
                                        qreal imageOffsetX, qreal imageOffsetY)
{
    // 与反向映射同口径的守卫：非有限/超范围不能进 int 转换（未定义行为）。
    return QPoint(widgetComponent(imageOffsetX + imgPos.x() * scaleFactor),
                  widgetComponent(imageOffsetY + imgPos.y() * scaleFactor));
}

bool RoiGeometry::imagePosFromWidget(const QPoint &widgetPos, double scaleFactor,
                                     int imageOffsetX, int imageOffsetY,
                                     int imageWidth, int imageHeight, QPointF &imgPos)
{
    // 与 HalconWindow::getImagePixelPos 原语义一致：越界（含右/下边界）拒绝，
    // 再向零截断回图像格，最后夹到最后一格。
    // 非正/非有限缩放会除零或产出 Inf；极大有限缩放的乘积也不能转 int（未定义行为）。
    if (imageWidth <= 0 || imageHeight <= 0 || !std::isfinite(scaleFactor) || scaleFactor <= 0.0)
        return false;
    const double scaledWidthRaw = static_cast<double>(imageWidth) * scaleFactor;
    const double scaledHeightRaw = static_cast<double>(imageHeight) * scaleFactor;
    if (!std::isfinite(scaledWidthRaw) || !std::isfinite(scaledHeightRaw))
        return false;
    // 绘制侧按 int 截断后的宽高铺图，反向边界必须同一截断语义：
    // 例如 10px × 0.55 = 5.5，实际绘制宽 5（控件 x=0..4），x=5 必须拒绝。
    const double scaledWidth = std::floor(scaledWidthRaw);
    const double scaledHeight = std::floor(scaledHeightRaw);
    const double relX = static_cast<double>(widgetPos.x()) - static_cast<double>(imageOffsetX);
    const double relY = static_cast<double>(widgetPos.y()) - static_cast<double>(imageOffsetY);
    if (relX < 0.0 || relX >= scaledWidth || relY < 0.0 || relY >= scaledHeight)
        return false;
    // relX/scaledWidthRaw < 1 ⇒ relX/scaleFactor < imageWidth ≤ INT_MAX，转换安全
    int imgX = static_cast<int>(relX / scaleFactor);
    int imgY = static_cast<int>(relY / scaleFactor);
    imgPos = QPointF(qBound(0, imgX, imageWidth - 1), qBound(0, imgY, imageHeight - 1));
    return true;
}
