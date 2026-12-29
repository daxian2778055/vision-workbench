// RoiGeometryTest（词条切片 B 图元族首抽）：ROI 手柄命中与拖拽映射的纯几何座。
// 纯几何断言：只构造形状与点，断言手柄命中、整体移动判定与拖拽后的形状；
// 不触控件、不触画布、不触图像（座不需 GUI 与 HALCON 图）。
// 红臂破坏位 = 线段整体移动的投影距离阈值（八像素）——线段腿当场红，余腿臂内原样绿。
#include <QtTest>
#include <QPointF>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <limits>

#include "RoiGeometry.h"
#include "RoiShape.h"

namespace {

// 统一变换参数：缩放一、偏移零（图像坐标即控件坐标）
constexpr double kScale = 1.0;
constexpr qreal kOffX = 0.0;
constexpr qreal kOffY = 0.0;

RoiShape makeRect()
{
    RoiShape s;
    s.type = RoiType::Rect;
    s.p1 = QPointF(10, 10);
    s.p2 = QPointF(50, 40);
    return s;
}

RoiShape makeRotated()
{
    RoiShape s;
    s.type = RoiType::RotatedRect;
    s.p1 = QPointF(100, 100);
    s.width = 40.0;
    s.height = 20.0;
    s.angleDeg = 0.0;
    return s;
}

RoiShape shapeFromFixture(const QJsonObject &obj)
{
    RoiShape s;
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("Rect")) s.type = RoiType::Rect;
    else if (type == QStringLiteral("RotatedRect")) s.type = RoiType::RotatedRect;
    else if (type == QStringLiteral("Line")) s.type = RoiType::Line;
    else if (type == QStringLiteral("Circle")) s.type = RoiType::Circle;
    else if (type == QStringLiteral("Point")) s.type = RoiType::Point;
    const auto p = obj.value(QStringLiteral("p1")).toArray();
    const auto q = obj.value(QStringLiteral("p2")).toArray();
    if (p.size() == 2) s.p1 = QPointF(p.at(0).toDouble(), p.at(1).toDouble());
    if (q.size() == 2) s.p2 = QPointF(q.at(0).toDouble(), q.at(1).toDouble());
    s.width = obj.value(QStringLiteral("width")).toDouble();
    s.height = obj.value(QStringLiteral("height")).toDouble();
    s.angleDeg = obj.value(QStringLiteral("angleDeg")).toDouble();
    return s;
}

RoiHandle handleFromFixture(const QString &text)
{
    if (text == QStringLiteral("C0")) return RoiHandle::C0;
    if (text == QStringLiteral("C1")) return RoiHandle::C1;
    if (text == QStringLiteral("C2")) return RoiHandle::C2;
    if (text == QStringLiteral("C3")) return RoiHandle::C3;
    if (text == QStringLiteral("Rotate")) return RoiHandle::Rotate;
    if (text == QStringLiteral("End1")) return RoiHandle::End1;
    if (text == QStringLiteral("End2")) return RoiHandle::End2;
    if (text == QStringLiteral("Move")) return RoiHandle::Move;
    return RoiHandle::None;
}

QPointF pointFromFixture(const QJsonValue &v)
{
    const auto a = v.toArray();
    return QPointF(a.at(0).toDouble(), a.at(1).toDouble());
}

}   // namespace

class RoiGeometryTest : public QObject
{
    Q_OBJECT

private slots:
    void testRectHandlesMoveAndDrag();   // 直角矩形族
    void testRotatedRectHandlesAndDrag();// 旋转矩形族
    void testLineHandlesMoveAndDrag();   // 线段族（红臂靶腿）
    void testCircleAndPoint();           // 圆与点族
    void testNoShapeThresholdAndGuards();// 无形状、阈值边界与两条守卫
    void testZoomPanFixture();           // OP-005：缩放/平移 ROI 夹具（独立手工期望）
    void testWidgetImageRoundTripBound(); // OP-051：图像↔控件往返误差上界
    void testRotatedRectAnalyticGroundTruth(); // OP-051：非零角度的解析真值
    void testThresholdIsWidgetSpaceAndTruncation(); // OP-051：阈值坐标空间与截断语义
    void testImagePosFromWidgetTruth();  // OP-051：控件→图像反向映射真值（与正向成对）
    void testFractionalScaleExtentTruncation(); // OP-051：小数缩放按绘制侧截断宽度判界
    void testDragClampsAndNormalizes();  // OP-051：拖拽退化/反向输入归一化与最小尺寸
    void testWidgetPosFromImageGuards();// OP-051：正向控件映射非有限/超范围守卫
    void testAxisAlignedBoundsAllTypes(); // OP-051：线段/点的包围盒契约
    void testHitAndDragRejectNonFiniteAndExtreme(); // OP-051：非有限 ROI/拖拽拒绝与极端坐标算术
    void testFieldPickNormalizesRect();  // OP-062：检测区域单字段取点归一化（含左/上反向）
    void testPolygonTextParsing();       // OP-062：ROI 多边形顶点串统一解析
};

void RoiGeometryTest::testWidgetImageRoundTripBound()
{
    // OP-051：widgetPosFromImage 取整（截断），因此往返误差不超过 1 个控件像素，
    // 即 1/scale 个图像像素。负坐标与任意偏移同样成立。
    RoiShape rect;
    rect.type = RoiType::Rect;
    rect.p1 = QPointF(10.4, 20.6);
    rect.p2 = QPointF(110.2, 80.1);
    const QVector<double> scales{0.5, 1.0, 2.0};
    const QVector<QPointF> offsets{QPointF(0, 0), QPointF(-13.5, 7.25)};
    for (const double scale : scales) {
        for (const QPointF &offset : offsets) {
            for (const RoiHandle handle : {RoiHandle::C0, RoiHandle::C1, RoiHandle::C2, RoiHandle::C3}) {
                const QPointF imagePos = RoiGeometry::handleImagePos(rect, handle);
                const QPoint widget = RoiGeometry::widgetPosFromImage(
                    imagePos, scale, offset.x(), offset.y());
                const QPointF back((widget.x() - offset.x()) / scale,
                                   (widget.y() - offset.y()) / scale);
                // 截断是逐轴误差 <1 个控件像素；欧氏距离上界是 sqrt(2)，不能按 1 断言。
                const bool bounded = qAbs(back.x() - imagePos.x()) <= 1.0 / scale + 1e-9
                    && qAbs(back.y() - imagePos.y()) <= 1.0 / scale + 1e-9;
                QVERIFY2(bounded,
                         qPrintable(QStringLiteral("scale=%1 h=%2 back=(%3,%4) img=(%5,%6)")
                                        .arg(scale).arg(int(handle))
                                        .arg(back.x()).arg(back.y())
                                        .arg(imagePos.x()).arg(imagePos.y())));
            }
        }
    }
}

void RoiGeometryTest::testRectHandlesMoveAndDrag()
{
    const RoiShape rect = makeRect();

    // 四角手柄命中（控件坐标即图像坐标）
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 10), kScale, kOffX, kOffY, true), RoiHandle::C0);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(50, 10), kScale, kOffX, kOffY, true), RoiHandle::C1);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(50, 40), kScale, kOffX, kOffY, true), RoiHandle::C2);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 40), kScale, kOffX, kOffY, true), RoiHandle::C3);
    // 内部点给整体移动；远离点无命中
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(30, 25), kScale, kOffX, kOffY, true), RoiHandle::Move);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(200, 200), kScale, kOffX, kOffY, true), RoiHandle::None);

    // 角点拖拽：C1 分轴（左上取新 y、右下取新 x），随后最小二像素夹持生效
    const RoiShape afterC1 = RoiGeometry::dragShape(rect, RoiHandle::C1, QPointF(60, 50), QPointF(50, 10));
    QVERIFY(qAbs(afterC1.p1.x() - 10.0) < 1e-9);
    QVERIFY(qAbs(afterC1.p1.y() - 50.0) < 1e-9);
    QVERIFY(qAbs(afterC1.p2.x() - 60.0) < 1e-9);
    QVERIFY(qAbs(afterC1.p2.y() - 52.0) < 1e-9);   // 高被夹到 左上 y 加二

    // 整体平移：两角同步加位移
    const RoiShape afterMove = RoiGeometry::dragShape(rect, RoiHandle::Move, QPointF(35, 30), QPointF(30, 25));
    QVERIFY(qAbs(afterMove.p1.x() - 15.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p1.y() - 15.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p2.x() - 55.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p2.y() - 45.0) < 1e-9);
}

void RoiGeometryTest::testRotatedRectHandlesAndDrag()
{
    const RoiShape rot = makeRotated();

    // 角点手柄（零角时即四角）与旋转柄（中心上方 高半加二十八）
    QCOMPARE(RoiGeometry::hitTest(rot, QPoint(80, 90), kScale, kOffX, kOffY, true), RoiHandle::C0);
    QCOMPARE(RoiGeometry::hitTest(rot, QPoint(120, 110), kScale, kOffX, kOffY, true), RoiHandle::C2);
    QCOMPARE(RoiGeometry::hitTest(rot, QPoint(100, 62), kScale, kOffX, kOffY, true), RoiHandle::Rotate);
    // 局部坐标内含给整体移动
    QCOMPARE(RoiGeometry::hitTest(rot, QPoint(105, 102), kScale, kOffX, kOffY, true), RoiHandle::Move);

    // 角点拖拽：按对角重算宽高与中心
    const RoiShape afterC0 = RoiGeometry::dragShape(rot, RoiHandle::C0, QPointF(70, 80), QPointF(80, 90));
    QVERIFY(qAbs(afterC0.width - 50.0) < 1e-9);
    QVERIFY(qAbs(afterC0.height - 30.0) < 1e-9);
    QVERIFY(qAbs(afterC0.p1.x() - 95.0) < 1e-9);
    QVERIFY(qAbs(afterC0.p1.y() - 95.0) < 1e-9);

    // 旋转柄：角度按向量算
    const RoiShape afterRot = RoiGeometry::dragShape(rot, RoiHandle::Rotate, QPointF(140, 60), QPointF(100, 100));
    QVERIFY(qAbs(afterRot.angleDeg - 45.0) < 1e-6);
}

void RoiGeometryTest::testLineHandlesMoveAndDrag()
{
    RoiShape line;
    line.type = RoiType::Line;
    line.p1 = QPointF(0, 0);
    line.p2 = QPointF(100, 0);

    QCOMPARE(RoiGeometry::hitTest(line, QPoint(0, 0), kScale, kOffX, kOffY, true), RoiHandle::End1);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(100, 0), kScale, kOffX, kOffY, true), RoiHandle::End2);
    // 距线段八像素内给整体移动，远处不给
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(50, 3), kScale, kOffX, kOffY, true), RoiHandle::Move);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(50, 50), kScale, kOffX, kOffY, true), RoiHandle::None);

    // 端点拖拽与整体平移
    const RoiShape afterEnd = RoiGeometry::dragShape(line, RoiHandle::End1, QPointF(10, 10), QPointF(0, 0));
    QVERIFY(qAbs(afterEnd.p1.x() - 10.0) < 1e-9);
    QVERIFY(qAbs(afterEnd.p1.y() - 10.0) < 1e-9);

    const RoiShape afterMove = RoiGeometry::dragShape(line, RoiHandle::Move, QPointF(55, 5), QPointF(50, 0));
    QVERIFY(qAbs(afterMove.p1.x() - 5.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p1.y() - 5.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p2.x() - 105.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p2.y() - 5.0) < 1e-9);
}

void RoiGeometryTest::testCircleAndPoint()
{
    RoiShape circle;
    circle.type = RoiType::Circle;
    circle.p1 = QPointF(50, 50);
    circle.p2 = QPointF(70, 50);   // 半径二十

    QCOMPARE(RoiGeometry::hitTest(circle, QPoint(70, 50), kScale, kOffX, kOffY, true), RoiHandle::C0);
    QCOMPARE(RoiGeometry::hitTest(circle, QPoint(55, 55), kScale, kOffX, kOffY, true), RoiHandle::Move);
    QCOMPARE(RoiGeometry::hitTest(circle, QPoint(100, 100), kScale, kOffX, kOffY, true), RoiHandle::None);

    // 半径点拖拽与圆心平移
    const RoiShape afterC0 = RoiGeometry::dragShape(circle, RoiHandle::C0, QPointF(80, 50), QPointF(70, 50));
    QVERIFY(qAbs(afterC0.p2.x() - 80.0) < 1e-9);
    QVERIFY(qAbs(afterC0.p2.y() - 50.0) < 1e-9);

    // 半径点拖到圆心：不得塌成零面积；保留原方向并夹到最小直径 2（与矩形最小 2 像素同原则）
    const RoiShape collapsed = RoiGeometry::dragShape(circle, RoiHandle::C0, circle.p1, circle.p2);
    QCOMPARE(collapsed.p2, QPointF(52, 50));
    // 非零但过短的拖拽向量按自身方向放大到 2
    const RoiShape shortDrag =
        RoiGeometry::dragShape(circle, RoiHandle::C0, QPointF(50, 51), circle.p2);
    QCOMPARE(shortDrag.p2, QPointF(50, 52));

    const RoiShape afterMove = RoiGeometry::dragShape(circle, RoiHandle::Move, QPointF(55, 55), QPointF(50, 50));
    QVERIFY(qAbs(afterMove.p1.x() - 55.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p1.y() - 55.0) < 1e-9);
    QVERIFY(qAbs(afterMove.p2.x() - 75.0) < 1e-9);

    // 点形状：单点手柄
    RoiShape point;
    point.type = RoiType::Point;
    point.p1 = QPointF(12, 13);
    QCOMPARE(RoiGeometry::hitTest(point, QPoint(12, 13), kScale, kOffX, kOffY, true), RoiHandle::C0);
    const RoiShape afterPoint = RoiGeometry::dragShape(point, RoiHandle::C0, QPointF(20, 21), QPointF(12, 13));
    QVERIFY(qAbs(afterPoint.p1.x() - 20.0) < 1e-9);
    QVERIFY(qAbs(afterPoint.p1.y() - 21.0) < 1e-9);
}

void RoiGeometryTest::testNoShapeThresholdAndGuards()
{
    RoiShape none;
    none.type = RoiType::None;
    QCOMPARE(RoiGeometry::hitTest(none, QPoint(0, 0), kScale, kOffX, kOffY, true), RoiHandle::None);

    const RoiShape rect = makeRect();
    // 阈值边界：七像素内命中、九像素外不命中
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 3), kScale, kOffX, kOffY, true), RoiHandle::C0);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 1), kScale, kOffX, kOffY, true), RoiHandle::None);

    // 守卫一：无图像时手柄命中仍在（命中在守卫之前），但不给整体移动
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 10), kScale, kOffX, kOffY, false), RoiHandle::C0);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(30, 25), kScale, kOffX, kOffY, false), RoiHandle::None);
    // 守卫二：缩放退化同样不给整体移动
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(30, 25), 0.0, kOffX, kOffY, true), RoiHandle::None);
    // 缩放退化时手柄全部塌到同一点：点在该点上也不得命中“假手柄”（旧实现返回 C0）。
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(0, 0), 0.0, 0, 0, true), RoiHandle::None);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(0, 0), 1e-12, 0, 0, true), RoiHandle::None);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(0, 0),
                                  std::numeric_limits<double>::quiet_NaN(), 0, 0, true),
             RoiHandle::None);
    // 正常缩放下同一手柄仍可命中：守卫不得把正常路径一起关掉（rect.p1=(10,10)）。
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 10), 1.0, 0, 0, true), RoiHandle::C0);
}

void RoiGeometryTest::testZoomPanFixture()
{
    const QString path = QFINDTESTDATA("fixtures/roi/zoom-pan-v1.json");
    QFile file(path);
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    const auto root = doc.object();
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 1);
    const auto tr = root.value(QStringLiteral("transform")).toObject();
    const double scale = tr.value(QStringLiteral("scale")).toDouble();
    const qreal offX = tr.value(QStringLiteral("offsetX")).toDouble();
    const qreal offY = tr.value(QStringLiteral("offsetY")).toDouble();
    QVERIFY(qAbs(scale - 2.0) < 1e-9 && qAbs(offX - 100.0) < 1e-9 && qAbs(offY - 50.0) < 1e-9);

    const auto cases = root.value(QStringLiteral("cases")).toArray();
    QCOMPARE(cases.size(), qsizetype(3));
    for (const auto &entry : cases) {
        const auto row = entry.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const RoiShape shape = shapeFromFixture(row.value(QStringLiteral("shape")).toObject());
        const auto probes = row.value(QStringLiteral("probes")).toArray();
        QVERIFY2(!probes.isEmpty(), qPrintable(id));
        for (const auto &probeValue : probes) {
            const auto probe = probeValue.toObject();
            const QJsonArray w = probe.value(QStringLiteral("widget")).toArray();
            const QPoint widget(int(w.at(0).toInt()), int(w.at(1).toInt()));
            const RoiHandle expected = handleFromFixture(
                probe.value(QStringLiteral("handle")).toString());
            const RoiHandle actual = RoiGeometry::hitTest(shape, widget, scale, offX, offY, true);
            QVERIFY2(actual == expected, qPrintable(id + QStringLiteral(" widget=")
                     + QString::number(widget.x()) + QStringLiteral(",")
                     + QString::number(widget.y())));
        }
    }

    const auto drags = root.value(QStringLiteral("drags")).toArray();
    QCOMPARE(drags.size(), qsizetype(2));
    for (const auto &entry : drags) {
        const auto row = entry.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const RoiShape shape = shapeFromFixture(row.value(QStringLiteral("shape")).toObject());
        const RoiShape after = RoiGeometry::dragShape(
            shape, handleFromFixture(row.value(QStringLiteral("handle")).toString()),
            pointFromFixture(row.value(QStringLiteral("endImage"))),
            pointFromFixture(row.value(QStringLiteral("startImage"))));
        const QPointF p1 = pointFromFixture(row.value(QStringLiteral("expectedP1")));
        const QPointF p2 = pointFromFixture(row.value(QStringLiteral("expectedP2")));
        QVERIFY2(qAbs(after.p1.x() - p1.x()) < 1e-6 && qAbs(after.p1.y() - p1.y()) < 1e-6,
                 qPrintable(id + QStringLiteral(" p1")));
        QVERIFY2(qAbs(after.p2.x() - p2.x()) < 1e-6 && qAbs(after.p2.y() - p2.y()) < 1e-6,
                 qPrintable(id + QStringLiteral(" p2")));
    }
}

void RoiGeometryTest::testRotatedRectAnalyticGroundTruth()
{
    // OP-051 真值：非零角度的旋转矩形。每个期望值都由解析式独立算出，
    // 不调用被测 helper（rotatedRectCorners / roiAxisAlignedBounds / handleImagePos）。
    // 图像坐标 y 向下；角度正方向按现有约定：局部 x 轴转向 +y（视觉上为顺时针）。
    const QPointF center(100.0, 100.0);
    const double w = 40.0;
    const double h = 20.0;
    const double hw = w / 2;
    const double hh = h / 2;
    const auto normDeg = [](double d) {
        while (d <= -180.0) d += 360.0;
        while (d > 180.0) d -= 360.0;
        return d;
    };
    for (const double angle : {0.0, 30.0, 45.0, 90.0, 135.0, -60.0}) {
        RoiShape shape;
        shape.type = RoiType::RotatedRect;
        shape.p1 = center;
        shape.width = w;
        shape.height = h;
        shape.angleDeg = angle;
        const double a = qDegreesToRadians(angle);
        const double ca = std::cos(a);
        const double sa = std::sin(a);
        const auto world = [&](double lx, double ly) {
            return QPointF(center.x() + ca * lx - sa * ly,
                           center.y() + sa * lx + ca * ly);
        };

        // ① 四角：局部 (−hw,−hh) (hw,−hh) (hw,hh) (−hw,hh)
        const QVector<QPointF> expected{world(-hw, -hh), world(hw, -hh),
                                       world(hw, hh), world(-hw, hh)};
        const QVector<QPointF> actual = rotatedRectCorners(shape);
        QCOMPARE(actual.size(), expected.size());
        for (int i = 0; i < expected.size(); ++i) {
            QVERIFY2(qAbs(actual.at(i).x() - expected.at(i).x()) < 1e-9
                         && qAbs(actual.at(i).y() - expected.at(i).y()) < 1e-9,
                     qPrintable(QStringLiteral("angle=%1 corner=%2 actual=(%3,%4) expected=(%5,%6)")
                                    .arg(angle).arg(i)
                                    .arg(actual.at(i).x()).arg(actual.at(i).y())
                                    .arg(expected.at(i).x()).arg(expected.at(i).y())));
        }

        // ② 外接框：半宽 = |hw·cos| + |hh·sin|，半高 = |hw·sin| + |hh·cos|
        const double ex = qAbs(hw * ca) + qAbs(hh * sa);
        const double ey = qAbs(hw * sa) + qAbs(hh * ca);
        const QRectF bounds = roiAxisAlignedBounds(shape);
        QVERIFY2(qAbs(bounds.left() - (center.x() - ex)) < 1e-9
                     && qAbs(bounds.top() - (center.y() - ey)) < 1e-9
                     && qAbs(bounds.width() - 2.0 * ex) < 1e-9
                     && qAbs(bounds.height() - 2.0 * ey) < 1e-9,
                 qPrintable(QStringLiteral("angle=%1 bounds=(%2,%3,%4,%5) expected=(%6,%7,%8,%9)")
                                .arg(angle).arg(bounds.left()).arg(bounds.top())
                                .arg(bounds.width()).arg(bounds.height())
                                .arg(center.x() - ex).arg(center.y() - ey)
                                .arg(2.0 * ex).arg(2.0 * ey)));

        // ③ 局部坐标内含：中心与局部内侧点给整体移动；非 90° 倍数时，
        //    外接框角点（内缩 1 像素）不属于形状，不得给整体移动（框≠形状）。
        QCOMPARE(RoiGeometry::hitTest(shape, QPoint(100, 100), 1.0, 0, 0, true), RoiHandle::Move);
        const QPointF inside = world(0.4 * hw, -0.3 * hh);
        QCOMPARE(RoiGeometry::hitTest(shape, QPoint(qRound(inside.x()), qRound(inside.y())),
                                     1.0, 0, 0, true), RoiHandle::Move);
        if (qAbs(std::fmod(qAbs(angle), 90.0)) > 1e-9) {
            const QPoint bboxCorner(qRound(center.x() - ex + 1.0),
                                   qRound(center.y() - ey + 1.0));
            QVERIFY2(RoiGeometry::hitTest(shape, bboxCorner, 1.0, 0, 0, true) != RoiHandle::Move,
                     qPrintable(QStringLiteral("angle=%1 外接框角点不得判定为形状内").arg(angle)));
        }

        // ④ 旋转柄往返：手柄位置拖回同一角度（360° 归一后应相等）
        const QPointF rotatePos = RoiGeometry::handleImagePos(shape, RoiHandle::Rotate);
        const RoiShape after = RoiGeometry::dragShape(shape, RoiHandle::Rotate, rotatePos, rotatePos);
        QVERIFY2(qAbs(normDeg(after.angleDeg) - normDeg(angle)) < 1e-6,
                 qPrintable(QStringLiteral("angle=%1 after=%2").arg(angle).arg(after.angleDeg)));

        // ⑤ 角点拖拽的解析期望：C1 沿局部 x 轴拖 +10 ⇒ 宽 +10、高不变、
        //    中心沿局部 x 轴移 +5（对角两端的中点）。
        const QPointF c1 = rotatedRectCorners(shape).at(1);
        const QPointF target(c1.x() + ca * 10.0, c1.y() + sa * 10.0);
        const RoiShape widened = RoiGeometry::dragShape(shape, RoiHandle::C1, target, c1);
        QVERIFY2(qAbs(widened.width - (w + 10.0)) < 1e-9
                     && qAbs(widened.height - h) < 1e-9,
                 qPrintable(QStringLiteral("angle=%1 widened=(%2,%3)")
                                .arg(angle).arg(widened.width).arg(widened.height)));
        const QPointF expectedCenter = world(5.0, 0.0);
        QVERIFY2(qAbs(widened.p1.x() - expectedCenter.x()) < 1e-9
                     && qAbs(widened.p1.y() - expectedCenter.y()) < 1e-9,
                 qPrintable(QStringLiteral("angle=%1 center=(%2,%3) expected=(%4,%5)")
                                .arg(angle).arg(widened.p1.x()).arg(widened.p1.y())
                                .arg(expectedCenter.x()).arg(expectedCenter.y())));
    }
}

void RoiGeometryTest::testThresholdIsWidgetSpaceAndTruncation()
{
    // OP-051：8 像素阈值在**控件坐标**，不是图像坐标。同一图像距离在不同缩放下判定不同：
    // 线段中点上方 6 图像像素 ⇒ scale=2 时是 12 控件像素（不命中），scale=0.5 时是 3（命中）。
    RoiShape line;
    line.type = RoiType::Line;
    line.p1 = QPointF(0, 0);
    line.p2 = QPointF(100, 0);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(100, 12), 2.0, 0, 0, true), RoiHandle::None);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(25, 3), 0.5, 0, 0, true), RoiHandle::Move);

    // 边界：恰好 8 控件像素命中，9 不命中。
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(50, 8), 1.0, 0, 0, true), RoiHandle::Move);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(50, 9), 1.0, 0, 0, true), RoiHandle::None);

    // widgetPosFromImage：先缩放、再加偏移、最后向零截断（负坐标不得变成向下取整）。
    const QPoint p = RoiGeometry::widgetPosFromImage(QPointF(-10.7, 20.9), 1.5, 3.2, -4.1);
    QCOMPARE(p, QPoint(int(3.2 + -10.7 * 1.5), int(-4.1 + 20.9 * 1.5)));
    QCOMPARE(p, QPoint(-12, 27));   // -12.85 → -12（向零），27.25 → 27
}

// OP-051：控件 → 图像反向映射。此前只有正向 widgetPosFromImage 是纯函数可测，
// 反向埋在 HalconWindow::getImagePixelPos 里；抽进 RoiGeometry 后钉住同一套语义：
// 减偏移 → 除以缩放 → 向零截断，右/下边界拒绝，非正/非有限缩放与空图像拒绝。
void RoiGeometryTest::testImagePosFromWidgetTruth()
{
    QPointF p;
    // scale=2、偏移 (10,20)、4×3 图 ⇒ 控件区 8×6
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(10, 20), 2.0, 10, 20, 4, 3, p));
    QCOMPARE(p, QPointF(0, 0));
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(15, 25), 2.0, 10, 20, 4, 3, p));
    QCOMPARE(p, QPointF(2, 2));   // 5/2=2.5 → 2（向零截断，不是四舍五入）
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(17, 25), 2.0, 10, 20, 4, 3, p));
    QCOMPARE(p, QPointF(3, 2));   // x=7/2=3.5 → 3
    QVERIFY2(!RoiGeometry::imagePosFromWidget(QPoint(18, 20), 2.0, 10, 20, 4, 3, p),
             "控件右边界（relX == 缩放后宽度）必须拒绝");
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(9, 20), 2.0, 10, 20, 4, 3, p));
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(10, 26), 2.0, 10, 20, 4, 3, p));
    // 缩放到小于 1：多个图像像素共享一个控件像素，反向取首个
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(1, 0), 0.5, 0, 0, 4, 3, p));
    QCOMPARE(p, QPointF(2, 0));   // 1/0.5=2
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(2, 0), 0.5, 0, 0, 4, 3, p));
    // 非正/非有限缩放、空图像：拒绝（原体 scale=0 会除零）
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(0, 0), 0.0, 0, 0, 4, 3, p));
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(0, 0), -1.0, 0, 0, 4, 3, p));
    QVERIFY(!RoiGeometry::imagePosFromWidget(
        QPoint(0, 0), std::numeric_limits<double>::quiet_NaN(), 0, 0, 4, 3, p));
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(0, 0), 1.0, 0, 0, 0, 3, p));
    // 极大但有限缩放：不得把乘积转 int 溢出；乘积超出 double 范围成 Inf 时必须拒绝
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(123, 77), 1e12, 10, 20, 4, 3, p));
    QCOMPARE(p, QPointF(0, 0));
    QVERIFY(!RoiGeometry::imagePosFromWidget(
        QPoint(0, 0), std::numeric_limits<double>::max(), 0, 0, 4, 3, p));
}

// OP-051：绘制侧用 int 截断后的控件宽高铺图（10×10、scale=0.55 ⇒ 5×5 像素，x/y=0..4）。
// 反向映射必须按同一截断尺寸判界，不能把 x=5 认成第 9 列；截断为 0 时整图不可点。
void RoiGeometryTest::testFractionalScaleExtentTruncation()
{
    QPointF p;
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(4, 0), 0.55, 0, 0, 10, 10, p));
    QCOMPARE(p, QPointF(7, 0));   // 4/0.55=7.27 → 7（向零截断）
    QVERIFY2(!RoiGeometry::imagePosFromWidget(QPoint(5, 0), 0.55, 0, 0, 10, 10, p),
             "10×0.55 截断为 5 像素，x=5 已是右边界外");
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(0, 5), 0.55, 0, 0, 10, 10, p));
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(0, 0), 0.1, 0, 0, 4, 3, p));
    // 带偏移同样按相对控件坐标判界；1.5 倍下 5px 图截断为 7，x=6 仍是最后一列
    QVERIFY(RoiGeometry::imagePosFromWidget(QPoint(16, 20), 1.5, 10, 20, 5, 5, p));
    QCOMPARE(p, QPointF(4, 0));   // 6/1.5=4
    QVERIFY(!RoiGeometry::imagePosFromWidget(QPoint(17, 20), 1.5, 10, 20, 5, 5, p));
}

// OP-051：拖拽退化/反向输入必须归一化并保持最小 2 像素，不得产生反序或零面积 ROI。
void RoiGeometryTest::testDragClampsAndNormalizes()
{
    RoiShape inverted;
    inverted.type = RoiType::Rect;
    inverted.p1 = QPointF(50, 40);   // 反序：p1 在右下
    inverted.p2 = QPointF(10, 10);
    // 反序起点先归一化，再整体移动（delta=(5,5)）
    const RoiShape moved = RoiGeometry::dragShape(inverted, RoiHandle::Move,
                                                  QPointF(15, 15), QPointF(10, 10));
    QCOMPARE(moved.p1, QPointF(15, 15));
    QCOMPARE(moved.p2, QPointF(55, 45));

    // C2 拖到左上角以内：仍保持 p1 为左上、最小 2×2（不得反序或零面积）
    const RoiShape clamped = RoiGeometry::dragShape(inverted, RoiHandle::C2,
                                                    QPointF(0, 0), QPointF(50, 40));
    QCOMPARE(clamped.p1, QPointF(10, 10));
    QCOMPARE(clamped.p2, QPointF(12, 12));

    // 旋转矩形角点拖到对角点：宽高夹到最小 2
    RoiShape rot;
    rot.type = RoiType::RotatedRect;
    rot.p1 = QPointF(100, 100);
    rot.width = 40;
    rot.height = 20;
    rot.angleDeg = 0;
    const QPointF corner = RoiGeometry::handleImagePos(rot, RoiHandle::C0);
    const QPointF opposite = RoiGeometry::handleImagePos(rot, RoiHandle::C2);
    const RoiShape tiny = RoiGeometry::dragShape(rot, RoiHandle::C0, opposite, corner);
    QCOMPARE(tiny.width, 2.0);
    QCOMPARE(tiny.height, 2.0);
}

// OP-051：正向控件映射的非有限/超范围守卫。旧实现直接 double→int：
// NaN/±Inf/超出 int 范围都是 C++ 未定义行为（MSVC 实测统一落 INT_MIN）。
void RoiGeometryTest::testWidgetPosFromImageGuards()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const int imax = std::numeric_limits<int>::max();
    const int imin = std::numeric_limits<int>::min();

    // 正常路径语义不变：缩放后加偏移，向零截断。
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(10.4, 20.6), 1.0, 0, 0), QPoint(10, 20));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(-10.7, 20.9), 1.5, 3.2, -4.1),
             QPoint(-12, 27));
    // NaN → 该轴原点，另一轴不受污染。
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(nan, 5.0), 1.0, 0, 0), QPoint(0, 5));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(5.0, nan), 1.0, 0, 0), QPoint(5, 0));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(1.0, 2.0), nan, 0, 0), QPoint(0, 0));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(1.0, 2.0), 1.0, nan, 0), QPoint(0, 2));
    // ±Inf 与超范围有限值饱和到 int 边界（含乘积溢出成 Inf 的情形）。
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(inf, -inf), 1.0, 0, 0),
             QPoint(imax, imin));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(1e300, -1e300), 1e300, 0, 0),
             QPoint(imax, imin));
    QCOMPARE(RoiGeometry::widgetPosFromImage(QPointF(3e9, -3e9), 1.0, 0, 0),
             QPoint(imax, imin));
}

// OP-051：roiAxisAlignedBounds 覆盖全部形状类型；线段归一化端点、点保持零面积。
void RoiGeometryTest::testAxisAlignedBoundsAllTypes()
{
    RoiShape line;
    line.type = RoiType::Line;
    line.p1 = QPointF(10, 30);
    line.p2 = QPointF(50, 5);
    QCOMPARE(roiAxisAlignedBounds(line), QRectF(10, 5, 40, 25));
    // 端点反序同样归一化
    line.p1 = QPointF(50, 5);
    line.p2 = QPointF(10, 30);
    QCOMPARE(roiAxisAlignedBounds(line), QRectF(10, 5, 40, 25));
    // 水平线高度 0：下游按 >1 判退化，这里不得伪造面积
    line.p1 = QPointF(0, 7);
    line.p2 = QPointF(9, 7);
    QCOMPARE(roiAxisAlignedBounds(line), QRectF(0, 7, 9, 0));

    RoiShape point;
    point.type = RoiType::Point;
    point.p1 = QPointF(7, 9);
    const QRectF pointBox = roiAxisAlignedBounds(point);
    QCOMPARE(pointBox.topLeft(), QPointF(7, 9));
    QVERIFY(pointBox.isEmpty());   // 零面积：调用方不得当成可裁剪区域

    QVERIFY(roiAxisAlignedBounds(RoiShape()).isEmpty());
}

// OP-051：非有限 ROI 几何不得制造假手柄或被拖成 NaN；极端有限坐标的控件差值不得走 int 溢出。
void RoiGeometryTest::testHitAndDragRejectNonFiniteAndExtreme()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // NaN 点端点经 widgetPosFromImage 会确定性落到原点；hitTest 必须按非法几何拒绝，
    // 否则在 (0,0) 附近点击会命中假 C0 手柄。
    RoiShape point;
    point.type = RoiType::Point;
    point.p1 = QPointF(nan, 5.0);
    QCOMPARE(RoiGeometry::hitTest(point, QPoint(0, 5), 1.0, 0, 0, true), RoiHandle::None);

    RoiShape line;
    line.type = RoiType::Line;
    line.p1 = QPointF(0, 0);
    line.p2 = QPointF(inf, 10);
    QCOMPARE(RoiGeometry::hitTest(line, QPoint(0, 0), 1.0, 0, 0, true), RoiHandle::None);

    RoiShape rect = makeRect();
    rect.p2 = QPointF(nan, 40);
    QCOMPARE(RoiGeometry::hitTest(rect, QPoint(10, 10), 1.0, 0, 0, true), RoiHandle::None);

    RoiShape rot = makeRotated();
    rot.angleDeg = inf;
    QCOMPARE(RoiGeometry::hitTest(rot, QPoint(100, 62), 1.0, 0, 0, true), RoiHandle::None);

    // 拖拽输入非有限：必须原样返回起态，不能污染有效 ROI
    RoiShape valid = makeRect();
    const RoiShape draggedNan = RoiGeometry::dragShape(valid, RoiHandle::Move,
                                                      QPointF(nan, 20), QPointF(30, 25));
    QCOMPARE(draggedNan.p1, valid.p1);
    QCOMPARE(draggedNan.p2, valid.p2);
    const RoiShape draggedInfStart = RoiGeometry::dragShape(valid, RoiHandle::Move,
                                                            QPointF(30, 25), QPointF(-inf, 25));
    QCOMPARE(draggedInfStart.p1, valid.p1);
    QCOMPARE(draggedInfStart.p2, valid.p2);

    // 非有限起始形状不得被拖成有限结果
    RoiShape bad = makeRect();
    bad.p1 = QPointF(nan, 10);
    const RoiShape draggedBad = RoiGeometry::dragShape(bad, RoiHandle::Move,
                                                       QPointF(60, 50), QPointF(50, 40));
    // NaN 不能用 == 比较：断言非法起态原样保留而非被替换成有限/另一组 NaN
    QVERIFY(std::isnan(draggedBad.p1.x()));
    QCOMPARE(draggedBad.p1.y(), 10.0);
    QCOMPARE(draggedBad.p2, bad.p2);

    // 极端但有限的负坐标：widgetPosFromImage 饱和到 INT_MIN，手柄距离比较仍应为 None 且无溢出
    RoiShape hugePoint;
    hugePoint.type = RoiType::Point;
    hugePoint.p1 = QPointF(-1e300, 0.0);
    QCOMPARE(RoiGeometry::hitTest(hugePoint, QPoint(100, 0), 1.0, 0, 0, true), RoiHandle::None);

    RoiShape hugeLine;
    hugeLine.type = RoiType::Line;
    hugeLine.p1 = QPointF(-1e300, 0.0);
    hugeLine.p2 = QPointF(1e300, 0.0);
    QCOMPARE(RoiGeometry::hitTest(hugeLine, QPoint(100, 0), 1.0, 0, 0, false), RoiHandle::None);
}

void RoiGeometryTest::testFieldPickNormalizesRect()
{
    // OP-062：检测区域单字段取点（field 0=左列 1=上行 2=宽度 3=高度）。
    // 初始检测区域：col=40,row=30,w=200,h=160。
    const RoiFieldPick base = RoiGeometry::applyFieldPick(40, 30, 200, 160, 0, QPointF(12.4, 99.0));
    QCOMPARE(base.col, 12);          // int(12.4+0.5)=12
    QCOMPARE(base.row, 30);
    QCOMPARE(base.width, 200);
    QCOMPARE(base.height, 160);
    const RoiFieldPick rounded = RoiGeometry::applyFieldPick(40, 30, 200, 160, 0, QPointF(12.5, 99.0));
    QCOMPARE(rounded.col, 13);       // int(12.5+0.5)=13

    const RoiFieldPick top = RoiGeometry::applyFieldPick(40, 30, 200, 160, 1, QPointF(99.0, 25.6));
    QCOMPARE(top.col, 40);
    QCOMPARE(top.row, 26);
    QCOMPARE(top.width, 200);
    QCOMPARE(top.height, 160);

    // 宽度：点右/下方按距离取正；点左/上方时左列/上行一起挪过去保证尺寸为正
    const RoiFieldPick widthRight =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 2, QPointF(250.4, 100.0));
    QCOMPARE(widthRight.col, 40);
    QCOMPARE(widthRight.width, 210);
    QCOMPARE(widthRight.row, 30);
    QCOMPARE(widthRight.height, 160);
    const RoiFieldPick widthLeft =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 2, QPointF(12.0, 100.0));
    QCOMPARE(widthLeft.col, 12);
    QCOMPARE(widthLeft.width, 28);
    const RoiFieldPick widthSame =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 2, QPointF(40.0, 100.0));
    QCOMPARE(widthSame.col, 40);
    QCOMPARE(widthSame.width, 1);    // 尺寸下限 1，不能写出 0 宽
    const RoiFieldPick widthJustLeft =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 2, QPointF(39.0, 100.0));
    QCOMPARE(widthJustLeft.col, 39);
    QCOMPARE(widthJustLeft.width, 1);

    const RoiFieldPick heightDown =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 3, QPointF(100.0, 200.0));
    QCOMPARE(heightDown.row, 30);
    QCOMPARE(heightDown.height, 170);
    const RoiFieldPick heightUp =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 3, QPointF(100.0, 10.0));
    QCOMPARE(heightUp.row, 10);
    QCOMPARE(heightUp.height, 20);
    const RoiFieldPick heightSame =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 3, QPointF(100.0, 30.0));
    QCOMPARE(heightSame.row, 30);
    QCOMPARE(heightSame.height, 1);

    // 其它字段值沿用原 switch default = 高度语义
    const RoiFieldPick fallback =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 99, QPointF(100.0, 10.0));
    QCOMPARE(fallback.row, 10);
    QCOMPARE(fallback.height, 20);
    QCOMPARE(fallback.width, 200);

    // 非有限取点：原样返回，不把 NaN/Inf 写进参数
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const RoiFieldPick badNan =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 2, QPointF(nan, 100.0));
    QCOMPARE(badNan.col, 40);
    QCOMPARE(badNan.width, 200);
    const RoiFieldPick badInf =
        RoiGeometry::applyFieldPick(40, 30, 200, 160, 3, QPointF(100.0, inf));
    QCOMPARE(badInf.row, 30);
    QCOMPARE(badInf.height, 160);
}

void RoiGeometryTest::testPolygonTextParsing()
{
    // OP-062：检测区域/屏蔽区多边形顶点串统一解析（空格分隔 x,y；非法项忽略，不产出 NaN/Inf）。
    QVERIFY(parseRoiPolygonText(QString()).isEmpty());
    QVERIFY(parseRoiPolygonText(QStringLiteral("   ")).isEmpty());
    QVector<QPointF> pts = parseRoiPolygonText(QStringLiteral(" 10,20  30.5,40  "));
    QCOMPARE(pts.size(), 2);
    QCOMPARE(pts.at(0), QPointF(10, 20));
    QCOMPARE(pts.at(1), QPointF(30.5, 40));

    pts = parseRoiPolygonText(QStringLiteral("10,20 bad 30, 40,50,60 nan,5 inf,6 70,80"));
    QCOMPARE(pts.size(), 2);
    QCOMPARE(pts.at(0), QPointF(10, 20));
    QCOMPARE(pts.at(1), QPointF(70, 80));
}

QTEST_MAIN(RoiGeometryTest)
#include "roi_geometry_test.moc"
