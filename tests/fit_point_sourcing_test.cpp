// 拟合点集订阅 + 初始化类型（VM「图形生成 → 直线 / 圆」）—— ADR-20261223 后纯 OpenCV/ImageFrame 版。
//
// 契约：
//  1. 两个拟合节点各有一个「点集」逻辑槽（下标 1），绑定后本轮不再要求输入图像；
//  2. 订阅是权威输入——订阅数据无效时直接判失败，不得回退到阈值图；
//  3. 现役点集载体：Point / 卡尺 Measure（type=="caliper"，extraValues=[col,row,...]）/
//     按坐标数值序列，以及 B1 聚合端口里携带的卡尺子结果；
//     旧 XLD / Region 图标载体已随 HALCON 链路退役，必须明确拒绝并给原因。
#include <QtTest>
#include <QSharedPointer>
#include <QVector>
#include <QPointF>
#include <cmath>
#include <limits>

#include <opencv2/imgproc.hpp>

#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "FitPointSource.h"

namespace {

QVector<QPointF> linePoints(double x0, double y0, double slope, double dx, int count)
{
    QVector<QPointF> points;
    points.reserve(count);
    for (int i = 0; i < count; ++i)
        points.append(QPointF(x0 + dx * i, y0 + slope * dx * i));
    return points;
}

QVector<QPointF> circlePoints(double cx, double cy, double radius, int count, double jitter = 0.0)
{
    QVector<QPointF> points;
    points.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double angle = 2.0 * 3.14159265358979323846 * i / count;
        const double r = radius + jitter * std::sin(3.0 * angle);
        points.append(QPointF(cx + r * std::cos(angle), cy + r * std::sin(angle)));
    }
    return points;
}

/// 卡尺点集载体（现役唯一的多点组订阅形态）。
QSharedPointer<DataObject> makeCaliperData(const QVector<QPointF> &points)
{
    MeasureResult caliper;
    caliper.type = QStringLiteral("caliper");
    caliper.valueName = QStringLiteral("边缘点");
    caliper.valid = true;
    caliper.value = points.size();
    for (const QPointF &point : points)
        caliper.extraValues << point.x() << point.y();
    auto data = QSharedPointer<DataObject>::create();
    data->setMeasureResult(caliper);
    return data;
}

QSharedPointer<DataObject> makeHorizontalLineImage(int width = 400, int height = 300)
{
    cv::Mat image(height, width, CV_8UC1, cv::Scalar(0));
    cv::line(image, cv::Point(50, 150), cv::Point(350, 150), cv::Scalar(255), 2);
    auto data = QSharedPointer<DataObject>::create();
    data->setImage(OpencvUtil::matToImage(image));
    return data;
}

QSharedPointer<DataObject> makeNumberArray(const QVector<double> &values)
{
    return QSharedPointer<DataObject>::create(DataObject::DataType::Array,
                                              QVariant::fromValue(values));
}

QSharedPointer<DataObject> makeNumberText(const QString &text)
{
    return QSharedPointer<DataObject>::create(DataObject::DataType::String, QVariant(text));
}

} // namespace

class FitPointSourcingTest : public QObject
{
    Q_OBJECT

private slots:
    void testPointSlotIsDeclaredOnBothNodes();
    void testLineFitsSubscribedPointsWithoutImage();
    void testSubscriptionWinsOverImage();
    void testInvalidSubscriptionDoesNotFallBackToImage();
    void testCaliperMeasureIsAcceptedAsPointSet();
    void testOtherMeasureIsRejected();
    void testSubscribedPointsFeedCircleFit();
    void testLegacyIconicTypesAreRejectedExplicitly();
    void testPerPointResultFieldsAndRejectionMask();
    void testCircleAngularCoverageOfArc();
    void testCoordinateSubscriptionBuildsPoints();
    void testCoordinateSubscriptionParsesText();
    void testCoordinateSubscriptionRejectsMismatchedSeries();
    void testNonFiniteSubscribedPointsDoNotPoisonCircleFit();
    void testCircleRejectionKeepsInnerPointsAndHonestResidual();
    void testCircleRejectionCannotBypassMinPoints();
    void testLineRejectionCannotBypassMinPoints();
    void testInputModeConflictsAreReported();
    void testImageModeRejectsNonGray8();
    void testImageModeOtsuHandlesNonZeroBackground();
};

void FitPointSourcingTest::testPointSlotIsDeclaredOnBothNodes()
{
    OpencvFitLineNode line;
    line.init();
    QCOMPARE(line.logicalInputPortCount(), 4);
    QCOMPARE(line.inputSlotName(OpencvFitLineNode::kPointSlot), FitPointSource::slotName());
    QCOMPARE(line.inputSlotName(OpencvFitLineNode::kPointXSlot), FitPointSource::pointXSlotName());
    QCOMPARE(line.inputSlotName(OpencvFitLineNode::kPointYSlot), FitPointSource::pointYSlotName());
    QCOMPARE(line.inputSlotType(OpencvFitLineNode::kPointSlot), PortDataType::Any);
    QVERIFY(!line.hasInputBinding(OpencvFitLineNode::kPointSlot));
    QVERIFY(line.requiresInputImage());
    line.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);
    QVERIFY(!line.requiresInputImage());
    QCOMPARE(line.getParam(QStringLiteral("initType")).toInt(), 0);
    QCOMPARE(line.getParam(QStringLiteral("inputMode")).toInt(), 0);

    OpencvFitCircleNode circle;
    circle.init();
    QCOMPARE(circle.logicalInputPortCount(), 4);
    QCOMPARE(circle.inputSlotName(OpencvFitCircleNode::kPointSlot), FitPointSource::slotName());
    QVERIFY(circle.requiresInputImage());
    circle.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
    QVERIFY(!circle.requiresInputImage());
    QCOMPARE(circle.getParam(QStringLiteral("initType")).toInt(), 1);

    OpencvFitLineNode coordinate;
    coordinate.init();
    coordinate.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    QVERIFY(!coordinate.requiresInputImage());
}

void FitPointSourcingTest::testLineFitsSubscribedPointsWithoutImage()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);

    const QVector<QPointF> points = linePoints(100.0, 200.0, 0.5, 2.0, 100);
    node.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY2(node.getOutputData(0) && node.getOutputData(0)->hasMeasureResult(),
             "订阅点集应能在没有输入图像时产出 Measure 结果");
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitAngle")).toDouble() - 26.5651) < 0.05);
    QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 100);
    QVERIFY(node.getParam(QStringLiteral("fitResidual")).toDouble() < 0.01);
    QCOMPARE(node.getParam(QStringLiteral("fitStatus")).toInt(), 1);
    QCOMPARE(node.getParam(QStringLiteral("fitInputCount")).toInt(), 100);
    QCOMPARE(node.getParam(QStringLiteral("fitMatchedCount")).toInt(), 100);
    QCOMPARE(node.getParam(QStringLiteral("fitPointMask")).toString().split(',').size(), 100);
    QCOMPARE(node.getParam(QStringLiteral("fitPointDistances")).toString().split(',').size(), 100);
    QCOMPARE(node.getParam(QStringLiteral("fitInputPoints")).toString().split(';').size(), 100);
}

void FitPointSourcingTest::testSubscriptionWinsOverImage()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);
    node.setParam(QStringLiteral("maxContours"), 3);

    node.setInputData(0, makeHorizontalLineImage());
    node.setInputData(OpencvFitLineNode::kPointSlot,
                      makeCaliperData(linePoints(100.0, 200.0, 0.5, 2.0, 60)));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitAngle")).toDouble() - 26.5651) < 0.05);
    QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 60);
}

void FitPointSourcingTest::testInvalidSubscriptionDoesNotFallBackToImage()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);

    node.setInputData(0, makeHorizontalLineImage());
    node.setInputData(OpencvFitLineNode::kPointSlot,
                      QSharedPointer<DataObject>::create(DataObject::DataType::Number,
                                                         QVariant(3.14)));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(!node.execute());
    QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
    QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("fitAngle")).toDouble(), 0.0);
    QVERIFY(!node.getOutputData(0));
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("点集")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
}

void FitPointSourcingTest::testCaliperMeasureIsAcceptedAsPointSet()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);

    const QVector<QPointF> points = linePoints(80.0, 60.0, -0.5, 2.0, 40);
    node.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitAngle")).toDouble() + 26.5651) < 0.05);
    QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 40);
}

void FitPointSourcingTest::testOtherMeasureIsRejected()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);

    MeasureResult lineResult;
    lineResult.type = QStringLiteral("line");
    lineResult.valid = true;
    lineResult.extraValues = QVector<double>({1.0, 0.0, 100.0, 100.0, 40.0});
    auto data = QSharedPointer<DataObject>::create();
    data->setMeasureResult(lineResult);

    node.setInputData(OpencvFitLineNode::kPointSlot, data);
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(!node.execute());
    QVERIFY(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("点集")));
}

void FitPointSourcingTest::testSubscribedPointsFeedCircleFit()
{
    OpencvFitCircleNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 10);

    // 圆心 (col=150,row=120)，半径 40
    node.setInputData(OpencvFitCircleNode::kPointSlot,
                      makeCaliperData(circlePoints(150.0, 120.0, 40.0, 72)));
    node.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitCol")).toDouble() - 150.0) < 2.0);
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitRow")).toDouble() - 120.0) < 2.0);
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitRadius")).toDouble() - 40.0) < 2.0);
    QVERIFY(node.getParam(QStringLiteral("fitPointCount")).toInt() > 10);
    QVERIFY(node.getParam(QStringLiteral("fitAngleRange")).toDouble() > 300.0);
}

void FitPointSourcingTest::testLegacyIconicTypesAreRejectedExplicitly()
{
    // 旧 XLD / Region 图标数据已随 HALCON 链路退役：必须判失败并说明原因，不得静默成功。
    for (DataObject::DataType type : {DataObject::DataType::XLD, DataObject::DataType::Region}) {
        auto data = QSharedPointer<DataObject>::create();
        data->setType(type);
        QVector<QVector<QPointF>> groups;
        QString reason;
        QVERIFY(!FitPointSource::collectGroups(data, &groups, &reason));
        QVERIFY2(!reason.isEmpty(), "拒绝旧图标类型时必须给出可读原因");
    }
}

void FitPointSourcingTest::testPerPointResultFieldsAndRejectionMask()
{
    QVector<QPointF> points = linePoints(20.0, 100.0, 0.0, 2.0, 50);
    points.append(QPointF(60.0, 140.0));

    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 10);
    node.setParam(QStringLiteral("rejectPoints"), 1);
    node.setParam(QStringLiteral("rejectDistance"), 1.0);
    node.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QCOMPARE(node.getParam(QStringLiteral("fitStatus")).toInt(), 1);
    QCOMPARE(node.getParam(QStringLiteral("fitInputCount")).toInt(), 51);
    QCOMPARE(node.getParam(QStringLiteral("fitMatchedCount")).toInt(), 50);
    QCOMPARE(node.getParam(QStringLiteral("fitRejectedCount")).toInt(), 1);

    const QStringList mask = node.getParam(QStringLiteral("fitPointMask")).toString().split(',');
    QCOMPARE(mask.size(), 51);
    QCOMPARE(mask.count(QStringLiteral("1")), 50);
    QCOMPARE(mask.count(QStringLiteral("0")), 1);
    QCOMPARE(mask.last(), QStringLiteral("0"));

    const QStringList distances =
        node.getParam(QStringLiteral("fitPointDistances")).toString().split(',');
    QCOMPARE(distances.size(), 51);
    QVERIFY2(distances.last().toDouble() > 20.0, "被剔除点仍要输出到拟合直线的距离");
    QCOMPARE(node.getParam(QStringLiteral("fitInputPoints")).toString().split(';').size(), 50);
}

void FitPointSourcingTest::testCircleAngularCoverageOfArc()
{
    QVector<QPointF> arc;
    for (int i = 0; i < 18; ++i) {
        const double angle = i * 10.0 * 3.14159265358979323846 / 180.0;
        arc.append(QPointF(200.0 + 50.0 * std::cos(angle),
                           150.0 + 50.0 * std::sin(angle)));
    }

    OpencvFitCircleNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);
    node.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(arc));
    node.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QCOMPARE(node.getParam(QStringLiteral("fitStatus")).toInt(), 1);
    QCOMPARE(node.getParam(QStringLiteral("fitInputCount")).toInt(), 18);
    QCOMPARE(node.getParam(QStringLiteral("fitMatchedCount")).toInt(), 18);
    const double start = node.getParam(QStringLiteral("fitStartAngle")).toDouble();
    const double range = node.getParam(QStringLiteral("fitAngleRange")).toDouble();
    QVERIFY(start >= 0.0 && start < 360.0);
    QVERIFY2(range > 90.0 && range < 300.0,
             qPrintable(QStringLiteral("170° 圆弧角度范围异常：%1").arg(range)));
}

void FitPointSourcingTest::testCoordinateSubscriptionBuildsPoints()
{
    QVector<double> xs;
    QVector<double> ys;
    for (int i = 0; i < 60; ++i) {
        xs.append(100.0 + 2.0 * i);
        ys.append(200.0 + 1.0 * i);
    }

    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 5);
    node.setParam(QStringLiteral("inputMode"), 1);
    node.setInputData(OpencvFitLineNode::kPointXSlot, makeNumberArray(xs));
    node.setInputData(OpencvFitLineNode::kPointYSlot, makeNumberArray(ys));
    node.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    node.setInputBinding(OpencvFitLineNode::kPointYSlot, 42, 0);

    QVERIFY(!node.requiresInputImage());
    QVERIFY(node.execute());
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitAngle")).toDouble() - 26.5651) < 0.05);
    QCOMPARE(node.getParam(QStringLiteral("fitInputCount")).toInt(), 60);
    QCOMPARE(node.getParam(QStringLiteral("fitMatchedCount")).toInt(), 60);
}

void FitPointSourcingTest::testCoordinateSubscriptionParsesText()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 3);
    node.setParam(QStringLiteral("inputMode"), 1);
    node.setInputData(OpencvFitLineNode::kPointXSlot,
                      makeNumberText(QStringLiteral("10,20,30,40,50")));
    node.setInputData(OpencvFitLineNode::kPointYSlot,
                      makeNumberText(QStringLiteral("10;20;30;40;50")));
    node.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    node.setInputBinding(OpencvFitLineNode::kPointYSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY(qAbs(node.getParam(QStringLiteral("fitAngle")).toDouble() - 45.0) < 0.05);
    QCOMPARE(node.getParam(QStringLiteral("fitInputCount")).toInt(), 5);
}

void FitPointSourcingTest::testCoordinateSubscriptionRejectsMismatchedSeries()
{
    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("inputMode"), 1);
    node.setInputData(OpencvFitLineNode::kPointXSlot,
                      makeNumberArray(QVector<double>({0.0, 1.0, 2.0})));
    node.setInputData(OpencvFitLineNode::kPointYSlot,
                      makeNumberArray(QVector<double>({0.0, 1.0, 2.0, 3.0})));
    node.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    node.setInputBinding(OpencvFitLineNode::kPointYSlot, 42, 0);
    QVERIFY(!node.execute());
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("数量不一致")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    OpencvFitLineNode half;
    half.init();
    half.setParam(QStringLiteral("inputMode"), 1);
    half.setInputData(OpencvFitLineNode::kPointXSlot,
                      makeNumberArray(QVector<double>({0.0, 1.0, 2.0})));
    half.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    QVERIFY(!half.execute());
    QVERIFY2(half.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("同时绑定")),
             qPrintable(half.getParam(QStringLiteral("lastError")).toString()));
}

void FitPointSourcingTest::testInputModeConflictsAreReported()
{
    OpencvFitLineNode pointMode;
    pointMode.init();
    pointMode.setParam(QStringLiteral("inputMode"), 0);
    pointMode.setInputData(OpencvFitLineNode::kPointXSlot,
                           makeNumberArray(QVector<double>({0.0, 1.0, 2.0})));
    pointMode.setInputBinding(OpencvFitLineNode::kPointXSlot, 42, 0);
    QVERIFY(!pointMode.execute());
    QVERIFY2(pointMode.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("按点")),
             qPrintable(pointMode.getParam(QStringLiteral("lastError")).toString()));

    OpencvFitLineNode coordinateMode;
    coordinateMode.init();
    coordinateMode.setParam(QStringLiteral("inputMode"), 1);
    coordinateMode.setInputData(OpencvFitLineNode::kPointSlot,
                                makeCaliperData(linePoints(0.0, 0.0, 1.0, 1.0, 10)));
    coordinateMode.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);
    QVERIFY(!coordinateMode.execute());
    QVERIFY2(coordinateMode.getParam(QStringLiteral("lastError")).toString().contains(QStringLiteral("按坐标")),
             qPrintable(coordinateMode.getParam(QStringLiteral("lastError")).toString()));
}

void FitPointSourcingTest::testNonFiniteSubscribedPointsDoNotPoisonCircleFit()
{
    QVector<double> xs;
    QVector<double> ys;
    constexpr double kPi = 3.14159265358979323846;
    for (int i = 0; i < 40; ++i) {
        const double a = 2.0 * kPi * i / 40.0;
        xs.append(100.0 + 20.0 * std::cos(a));
        ys.append(100.0 + 20.0 * std::sin(a));
    }
    xs.append(std::numeric_limits<double>::quiet_NaN());
    ys.append(1.0);
    xs.append(std::numeric_limits<double>::infinity());
    ys.append(2.0);
    xs.append(3.0);
    ys.append(std::numeric_limits<double>::quiet_NaN());

    OpencvFitCircleNode circle;
    circle.init();
    circle.setParam(QStringLiteral("minPoints"), 3);
    circle.setParam(QStringLiteral("inputMode"), 1);
    circle.setInputData(OpencvFitCircleNode::kPointXSlot, makeNumberArray(xs));
    circle.setInputData(OpencvFitCircleNode::kPointYSlot, makeNumberArray(ys));
    circle.setInputBinding(OpencvFitCircleNode::kPointXSlot, 42, 0);
    circle.setInputBinding(OpencvFitCircleNode::kPointYSlot, 42, 0);

    QVERIFY2(circle.execute(), "有限点仍够一组圆，不该因混入坏点整体失败");
    const double col = circle.getParam(QStringLiteral("fitCol")).toDouble();
    const double row = circle.getParam(QStringLiteral("fitRow")).toDouble();
    const double radius = circle.getParam(QStringLiteral("fitRadius")).toDouble();
    QVERIFY2(std::isfinite(col) && std::isfinite(row) && std::isfinite(radius),
             qPrintable(QStringLiteral("拟合结果含非有限值：col=%1 row=%2 r=%3")
                            .arg(col).arg(row).arg(radius)));
    QVERIFY(qAbs(col - 100.0) < 1.0 && qAbs(row - 100.0) < 1.0);
    QVERIFY(qAbs(radius - 20.0) < 1.0);
}

void FitPointSourcingTest::testCircleRejectionKeepsInnerPointsAndHonestResidual()
{
    constexpr double kPi = 3.14159265358979323846;
    QVector<QPointF> pts = circlePoints(100.0, 100.0, 20.0, 64);
    for (int i = 0; i < 6; ++i) {
        const double a = 2.0 * kPi * i / 6.0;
        pts.append(QPointF(100.0 + 8.0 * std::cos(a), 100.0 + 8.0 * std::sin(a)));
    }
    pts.append(QPointF(180.0, 100.0));

    QVector<double> xs;
    QVector<double> ys;
    for (const QPointF &p : pts) {
        xs.append(p.x());
        ys.append(p.y());
    }

    OpencvFitCircleNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 10);
    node.setParam(QStringLiteral("rejectPoints"), 1);
    node.setParam(QStringLiteral("rejectDistance"), 1.0);
    node.setParam(QStringLiteral("inputMode"), 1);
    node.setInputData(OpencvFitCircleNode::kPointXSlot, makeNumberArray(xs));
    node.setInputData(OpencvFitCircleNode::kPointYSlot, makeNumberArray(ys));
    node.setInputBinding(OpencvFitCircleNode::kPointXSlot, 42, 0);
    node.setInputBinding(OpencvFitCircleNode::kPointYSlot, 42, 0);

    QVERIFY(node.execute());
    QCOMPARE(node.getParam(QStringLiteral("fitRejectedCount")).toInt(), 1);
    QVERIFY2(qAbs(node.getParam(QStringLiteral("fitRadius")).toDouble() - 20.0) < 1.0,
             "剔除远点后外接圆半径应回到 20");
    const QStringList mask =
        node.getParam(QStringLiteral("fitPointMask")).toString().split(',');
    QCOMPARE(mask.size(), pts.size());
    QCOMPARE(mask.count(QStringLiteral("0")), 1);
    QCOMPARE(mask.last(), QStringLiteral("0"));
    QVERIFY2(node.getParam(QStringLiteral("fitResidual")).toDouble() > 1.0,
             "残差必须计入被剔的远点");
}

void FitPointSourcingTest::testCircleRejectionCannotBypassMinPoints()
{
    QVector<QPointF> pts = circlePoints(100.0, 100.0, 20.0, 12);
    for (int i = 0; i < 8; ++i)
        pts.append(QPointF(170.0 + i, 100.0 + i));
    QVector<double> xs, ys;
    for (const QPointF &p : pts) {
        xs.append(p.x());
        ys.append(p.y());
    }

    OpencvFitCircleNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 10);
    node.setParam(QStringLiteral("rejectPoints"), 100);
    node.setParam(QStringLiteral("rejectDistance"), 0.5);
    node.setParam(QStringLiteral("inputMode"), 1);
    node.setInputData(OpencvFitCircleNode::kPointXSlot, makeNumberArray(xs));
    node.setInputData(OpencvFitCircleNode::kPointYSlot, makeNumberArray(ys));
    node.setInputBinding(OpencvFitCircleNode::kPointXSlot, 42, 0);
    node.setInputBinding(OpencvFitCircleNode::kPointYSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY2(node.getParam(QStringLiteral("fitPointCount")).toInt() >= 10,
             "剔除后参与拟合的点数不能低于 minPoints");
}

void FitPointSourcingTest::testLineRejectionCannotBypassMinPoints()
{
    QVector<QPointF> pts = linePoints(20.0, 100.0, 0.0, 2.0, 40);
    for (int i = 0; i < 10; ++i)
        pts.append(QPointF(400.0 + i * 8.0, 500.0 - i * 3.0));

    OpencvFitLineNode node;
    node.init();
    node.setParam(QStringLiteral("minPoints"), 45);
    node.setParam(QStringLiteral("rejectPoints"), 100);
    node.setParam(QStringLiteral("rejectDistance"), 1.0);
    node.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(pts));
    node.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);

    QVERIFY(node.execute());
    QVERIFY2(node.getParam(QStringLiteral("fitPointCount")).toInt() >= 45,
             "剔除后参与拟合的点数不能低于 minPoints");
    QCOMPARE(node.getParam(QStringLiteral("fitStatus")).toInt(), 1);
}

void FitPointSourcingTest::testImageModeRejectsNonGray8()
{
    // 图像模式（未订阅点集）的非 8 位输入必须显式判红并给可读原因：
    // 16 位图直接进 findContours 会抛 OpenCV 异常（报错不可读），阈值 1..255 也按 8 位写死。
    auto make16Bit = []() {
        cv::Mat img(120, 160, CV_16UC1, cv::Scalar(0));
        cv::line(img, cv::Point(20, 60), cv::Point(140, 60), cv::Scalar(4000), 2);
        auto data = QSharedPointer<DataObject>::create();
        data->setImage(OpencvUtil::matToImage(img));
        return data;
    };

    {
        OpencvFitLineNode node;
        node.init();
        node.setParam(QStringLiteral("minPoints"), 5);
        node.setInputData(0, make16Bit());
        QVERIFY2(!node.execute(), "直线拟合：16 位图必须显式失败");
        QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "直线拟合：16 位必须判红");
        const QString why = node.getParam(QStringLiteral("lastError")).toString();
        QVERIFY2(why.contains(QStringLiteral("8 位")), qPrintable(why));
        QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 0);
        QVERIFY(!node.getOutputData(0));
    }
    {
        OpencvFitCircleNode node;
        node.init();
        node.setParam(QStringLiteral("minPoints"), 5);
        node.setInputData(0, make16Bit());
        QVERIFY2(!node.execute(), "圆拟合：16 位图必须显式失败");
        QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "圆拟合：16 位必须判红");
        const QString why = node.getParam(QStringLiteral("lastError")).toString();
        QVERIFY2(why.contains(QStringLiteral("8 位")), qPrintable(why));
        QCOMPARE(node.getParam(QStringLiteral("fitPointCount")).toInt(), 0);
        QVERIFY(!node.getOutputData(0));
    }
    // 对照：8 位灰度图仍能正常拟合（拒绝不得误伤正常路径）
    {
        OpencvFitLineNode node;
        node.init();
        node.setParam(QStringLiteral("minPoints"), 5);
        node.setInputData(0, makeHorizontalLineImage());
        QVERIFY2(node.execute(), "直线拟合：8 位灰度图应成功");
        QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
        QVERIFY(node.getParam(QStringLiteral("fitPointCount")).toInt() >= 5);
    }
}

void FitPointSourcingTest::testImageModeOtsuHandlesNonZeroBackground()
{
    // 背景 100、亮圆 200（圆心 (64,64)、半径 30）：旧 threshold(...,1) 会把整图
    // 当前景、外框被当成一个假圆（半径 ~90）；Otsu 应只分离出亮圆轮廓。
    cv::Mat img(128, 128, CV_8UC1, cv::Scalar(100));
    cv::circle(img, cv::Point(64, 64), 30, cv::Scalar(200), cv::FILLED);
    auto data = QSharedPointer<DataObject>::create();
    data->setImage(OpencvUtil::matToImage(img));

    OpencvFitCircleNode circle;
    circle.init();
    circle.setParam(QStringLiteral("minPoints"), 5);
    circle.setInputData(0, data);
    QVERIFY2(circle.execute(), "非零背景灰度图应能拟合亮圆");
    const double rad = circle.getParam(QStringLiteral("fitRadius")).toDouble();
    const double col = circle.getParam(QStringLiteral("fitCol")).toDouble();
    const double row = circle.getParam(QStringLiteral("fitRow")).toDouble();
    QVERIFY2(qAbs(rad - 30.0) <= 3.0,
             qPrintable(QStringLiteral("亮圆半径应约 30，实际 %1").arg(rad)));
    QVERIFY2(std::hypot(col - 64.0, row - 64.0) <= 3.0,
             qPrintable(QStringLiteral("亮圆圆心应约 (64,64)，实际 (%1,%2)").arg(col).arg(row)));

    // 均匀灰图：Otsu 无前景轮廓，必须显式判红而不是把整图当前景报假结果。
    cv::Mat flat(64, 64, CV_8UC1, cv::Scalar(100));
    auto flatData = QSharedPointer<DataObject>::create();
    flatData->setImage(OpencvUtil::matToImage(flat));
    OpencvFitLineNode line;
    line.init();
    line.setParam(QStringLiteral("minPoints"), 5);
    line.setInputData(0, flatData);
    QVERIFY2(!line.execute(), "均匀灰图不得报假拟合");
    QVERIFY(!line.getParam(QStringLiteral("moduleStatus")).toBool());
}

QTEST_MAIN(FitPointSourcingTest)
#include "fit_point_sourcing_test.moc"
