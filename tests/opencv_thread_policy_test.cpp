// OpenCvThreadPolicyTest（WS-23）：按活动流程数分配 OpenCV 线程预算的契约座。
//
// 三条契约：
//  ① 线程预算公式：N<=1 保持默认全部核心；N>1 时 max(1, 逻辑核数 - (N - 1))，单调不增、下限 1。
//  ② 登记/注销：acquire/release 立即把预算应用到 cv::getNumThreads()，归零恢复默认；
//     多余的 release 不会把计数减成负数。
//  ③ 真执行器接线：连续流程 worker 线程启动即登记、停止退出即注销（FlowExecutor::run 守卫）。
#include <QtTest/QtTest>
#include <QCoreApplication>
#include <QPointF>
#include <QString>

#include <opencv2/core/utility.hpp>

#include "OpenCvThreadPolicy.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "FlowScene.h"
#include "NodeBase.h"

class OpenCvThreadPolicyTest : public QObject
{
    Q_OBJECT

private slots:
    void poolThreadsFollowActiveFlows();
    void acquireReleaseUpdatesOpenCvPool();
    void runningExecutorRegistersAndUnregisters();
};

void OpenCvThreadPolicyTest::poolThreadsFollowActiveFlows()
{
    const int ideal = OpenCvThreadPolicy::idealThreads();
    QVERIFY2(ideal >= 1, "逻辑核数至少为 1");
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(0), ideal);
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(1), ideal);
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(2), qMax(1, ideal - 1));
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(3), qMax(1, ideal - 2));
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(ideal), 1);
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(ideal + 5), 1);
    QCOMPARE(OpenCvThreadPolicy::poolThreadsFor(1000), 1);
    int prev = OpenCvThreadPolicy::poolThreadsFor(1);
    for (int n = 2; n <= ideal + 3; ++n) {
        const int cur = OpenCvThreadPolicy::poolThreadsFor(n);
        QVERIFY2(cur <= prev, "活动流程数增加时线程预算不得上升");
        QVERIFY2(cur >= 1, "线程预算下限为 1");
        prev = cur;
    }
}

void OpenCvThreadPolicyTest::acquireReleaseUpdatesOpenCvPool()
{
    QCOMPARE(OpenCvThreadPolicy::activeFlows(), 0);
    const int ideal = OpenCvThreadPolicy::idealThreads();
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);

    QCOMPARE(OpenCvThreadPolicy::acquire(), 1);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);
    QCOMPARE(OpenCvThreadPolicy::acquire(), 2);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), OpenCvThreadPolicy::poolThreadsFor(2));
    QCOMPARE(OpenCvThreadPolicy::acquire(), 3);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), OpenCvThreadPolicy::poolThreadsFor(3));

    QCOMPARE(OpenCvThreadPolicy::release(), 2);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), OpenCvThreadPolicy::poolThreadsFor(2));
    QCOMPARE(OpenCvThreadPolicy::release(), 1);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);
    QCOMPARE(OpenCvThreadPolicy::release(), 0);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);
    // 多余的 release 不得把计数减成负数，也不得改变已恢复的默认线程数。
    QCOMPARE(OpenCvThreadPolicy::release(), 0);
    QCOMPARE(OpenCvThreadPolicy::activeFlows(), 0);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);
}

void OpenCvThreadPolicyTest::runningExecutorRegistersAndUnregisters()
{
    QCOMPARE(OpenCvThreadPolicy::activeFlows(), 0);
    const int ideal = OpenCvThreadPolicy::idealThreads();

    FlowScene scene;
    NodeBase *delay = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("延时"));
    QVERIFY2(delay != nullptr, "创建延时节点失败");
    delay->setParam(QStringLiteral("delayMs"), 40);

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowName(QStringLiteral("ThreadPolicyFlow"));
    exec->setFlowMode(FlowMode::Continuous);
    exec->setLoopIntervalMs(0);
    exec->setStatsLogIntervalMs(0);
    exec->setFlowScene(&scene);
    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_COMPARE_WITH_TIMEOUT(OpenCvThreadPolicy::activeFlows(), 1, 5000);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);

    // 第二个流程同时跑：活动流程数 2，OpenCV 线程池按预算收窄。
    FlowScene scene2;
    NodeBase *delay2 = scene2.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("延时"));
    QVERIFY2(delay2 != nullptr, "创建第二个延时节点失败");
    delay2->setParam(QStringLiteral("delayMs"), 40);
    auto token2 = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec2 = token2->executor();
    exec2->setFlowName(QStringLiteral("ThreadPolicyFlow2"));
    exec2->setFlowMode(FlowMode::Continuous);
    exec2->setLoopIntervalMs(0);
    exec2->setStatsLogIntervalMs(0);
    exec2->setFlowScene(&scene2);
    QCOMPARE(exec2->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_COMPARE_WITH_TIMEOUT(OpenCvThreadPolicy::activeFlows(), 2, 5000);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), OpenCvThreadPolicy::poolThreadsFor(2));

    // 停一个：回到 1 个活动流程，线程池恢复默认。
    exec2->stopExecution();
    QVERIFY2(exec2->wait(8000), "第二个执行器线程未退出");
    QTRY_COMPARE_WITH_TIMEOUT(OpenCvThreadPolicy::activeFlows(), 1, 5000);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);

    exec->stopExecution();
    QVERIFY2(exec->wait(8000), "第一个执行器线程未退出");
    QTRY_COMPARE_WITH_TIMEOUT(OpenCvThreadPolicy::activeFlows(), 0, 5000);
    QCOMPARE(OpenCvThreadPolicy::appliedThreads(), ideal);
}

QTEST_MAIN(OpenCvThreadPolicyTest)
#include "opencv_thread_policy_test.moc"
