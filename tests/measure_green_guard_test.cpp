// 测量簇的"静默绿灯"守卫（ADR-20261223 后只保留现役 OpenCV 节点的可读失败原因断言）。
// 旧 FitLine/FitCircle/Area(HALCON) 节点已退役，其专项守卫随旧链路一起退役并记入清单。
#include "OpencvAngleNode.h"
#include "NodeBase.h"
#include "HalconNode.h"

#include <QtTest/QtTest>
#include <QSharedPointer>
#include "DataObject.h"

class MeasureGreenGuardTest : public QObject
{
    Q_OBJECT
private slots:
    // 正常失败（非异常）也要带可读原因——2026-10-26 复核要求的自动化腿
    void degenerateAngleCarriesReadableReason();
};

void MeasureGreenGuardTest::degenerateAngleCarriesReadableReason()
{
    // 线段 A 的两端点重合 ⇒ 夹角无定义。判红之外，面板必须能看到为什么
    //（lastError 是"原因键"，执行器会把它推到结果面板）。
    OpencvAngleNode node;
    node.init();
    node.setParam(QStringLiteral("r1a"), 100);
    node.setParam(QStringLiteral("c1a"), 100);
    node.setParam(QStringLiteral("r1b"), 100);   // 与 r1a/c1a 重合
    node.setParam(QStringLiteral("c1b"), 100);
    node.setParam(QStringLiteral("r2a"), 100);
    node.setParam(QStringLiteral("c2a"), 200);
    node.setParam(QStringLiteral("r2b"), 200);
    node.setParam(QStringLiteral("c2b"), 200);
    node.run(false);

    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "线段退化却判了绿");
    const QString why = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(!why.isEmpty(), "判红但没有 lastError：面板上看不到原因");
    QVERIFY2(why.contains(QStringLiteral("线段")), qPrintable(QStringLiteral("原因不含关键词：%1").arg(why)));
}

QTEST_MAIN(MeasureGreenGuardTest)
#include "measure_green_guard_test.moc"
