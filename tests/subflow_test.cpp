// FR15.10 运行期子流程（方案 B：方案内命名子图）契约测试。
//
// 对应 docs/子流程复用设计草案.md 的验收口径：
//  ① 定义校验：<2 算子 / 重名 / 成员已属于其它定义 / 跨边界连线 / 入口或出口不唯一 → 显式失败；
//  ② 定义随方案 extras 往返一致；
//  ③ 端到端执行：成员被主遍历跳过、由调用点内联调度恰好一遍（执行次数是硬指标），
//     出口结果回写调用点输出端口并传到下游；
//  ④ 隔离：两个调用点各调同一子流程一次，各自结果互不污染（草案"命名空间回归"条目）；
//  ⑤ 递归被拒绝且给出清晰原因；未定义名字可见报错（不静默跑旧逻辑）。
#include "FlowScene.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "NodeBase.h"
#include "NodeRegistry.h"
#include "NodeGraphicsItem.h"
#include "DataObject.h"
#include "Port.h"
#include "SubFlowDefs.h"
#include "DelayNode.h"

#include <QtTest/QtTest>
#include <QCoreApplication>
#include <QPointF>

class SubFlowTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();

    void testDefineValidation();
    void testDefJsonRoundTrip();
    void testExecutionEndToEnd();
    void testMemberInputPropagationMinimal();   // P0 语义 vs 成员映射隔离用例（无循环）
    void testSubFlowWithNestedLoopPropagates(); // 子流程成员含循环时数值是否传播
    void testSubFlowInsideLoopRunsPerIteration();
    void testLocalExecutionCollectsSubFlowDefinitions();
    void testIncrementalExecutionInsideSubFlowUsesInternalTopology();
    void testLocalExecutionSchedulesLoopBodyOncePerIteration();
    void testLocalExecutionInsideSubFlowLoopUsesInternalDependencies();
    void testSubFlowConditionalBranchesStayInactiveAcrossRunsAndLocalExecution();
    void testTwoCallersIsolation();
    void testSharedUpstreamTwoCallersConvergeInPlanMode();
    void testRecursionRejected();
    void testUndefinedRejected();
    void testUnfedSubFlowCallerStaysGreenAndEmpty();
    void testLoopBodyOverlapIsReportedBroken();
};

namespace {

NodeBase *addNodeById(FlowScene *scene, const QString &typeId, const QPointF &pos)
{
    // createNodeByTypeIdOrName 只创建 + init()（建端口），**不入场景**——
    // 必须再走 adoptNode（挂图元 + m_nodeItems + nodeAdded），否则选择/定义都看不到它
    NodeBase *n = scene->createNodeByTypeIdOrName(typeId, NodeBase::LOGIC, typeId);
    if (n)
        scene->adoptNode(n, pos);
    return n;
}

NodeBase *addFormula(FlowScene *scene, const QString &expression, const QPointF &pos)
{
    NodeBase *n = addNodeById(scene, QStringLiteral("FormulaNode"), pos);
    if (n)
        n->setParam(QStringLiteral("expression"), expression);
    return n;
}

NodeBase *addDelay(FlowScene *scene, const QPointF &pos)
{
    NodeBase *n = addNodeById(scene, QStringLiteral("DelayNode"), pos);
    if (n)
        n->setParam(QStringLiteral("delayMs"), 1);
    return n;
}

NodeBase *addCaller(FlowScene *scene, const QString &subFlowName, const QPointF &pos)
{
    NodeBase *n = addNodeById(scene, QStringLiteral("SubFlowNode"), pos);
    if (n)
        n->setParam(QStringLiteral("subFlowName"), subFlowName);
    return n;
}

void connectNodes(FlowScene *scene, NodeBase *from, NodeBase *to)
{
    QVERIFY(scene->createConnection(from->outputPorts().first(),
                                    to->inputPorts().first(), true));
}

void selectOnly(FlowScene *scene, const QList<NodeBase *> &nodes)
{
    scene->clearSelection();
    for (NodeBase *n : nodes) {
        if (NodeGraphicsItem *item = scene->getGraphicsItemForNode(n))
            item->setSelected(true);
    }
}

struct RoundResult {
    int okRuns = 0;
    QHash<QString, bool> lastByNode;   // fullName → 最近一次成功与否
    QHash<QString, int> runCounts;     // fullName → 成功执行次数
    QHash<QString, int> skippedCounts; // fullName → 本轮跳过信号次数
    QHash<QString, int> subflowSchedulingSkips; // 子流程内联阶段的错误补标
    QStringList errors;
};

RoundResult runOneRound(FlowScene *scene, bool planDriven = false)
{
    RoundResult r;
    // P3c：节点归属改持令牌（弱引用）⇒ 执行器本体必须由令牌拥有，节点才借得到。
    // 栈上本体没有令牌 ⇒ ownerExecutor() 恒空 ⇒ 子流程调用会走"无执行器"空转。
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    const auto c1 = QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                                     [&](NodeBase *n, bool ok) {
                                         if (!n)
                                             return;
                                         r.lastByNode.insert(n->fullName(), ok);
                                         if (ok) {
                                             ++r.okRuns;
                                             ++r.runCounts[n->fullName()];
                                         }
                                     },
                                     Qt::DirectConnection);
    const auto c2 = QObject::connect(exec, &FlowExecutor::executionError, exec,
                                     [&](const QString &msg) { r.errors << msg; },
                                     Qt::DirectConnection);
    const auto c3 = QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                                      [&](NodeBase *n, const QString &) {
                                          if (!n)
                                              return;
                                          ++r.skippedCounts[n->fullName()];
                                          // 主遍历在 LoopNode 执行前的“由循环调度”是既有正常信号；
                                          // 本次缺陷是子流程在真实执行后又补一次同名跳过。
                                          // 这里用执行计数区分：已有成功执行后的跳过才是错误补标。
                                          if (r.runCounts.value(n->fullName()) > 0)
                                              ++r.subflowSchedulingSkips[n->fullName()];
                                      },
                                      Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("SubFlowTest"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setPlanDrivenEnabled(planDriven);
    exec->setFlowScene(scene);
    exec->startExecution();
    bool finished = exec->wait(15000);
    if (!finished) {
        exec->stopExecution();
        exec->wait(3000);
    }
    exec->setFlowScene(nullptr);
    QCoreApplication::processEvents();
    QObject::disconnect(c1);
    QObject::disconnect(c2);
    QObject::disconnect(c3);
    return r;
}

double readOutNumber(NodeBase *node)
{
    if (!node)
        return qQNaN();
    const auto out = node->getOutputData(0);
    if (!out)
        return qQNaN();
    return out->getData().toDouble();
}

void registerTwoInputMergeProbe();

} // namespace

void SubFlowTest::initTestCase()
{
    registerAllNodes();
    registerTwoInputMergeProbe();
}

void SubFlowTest::testDefineValidation()
{
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *m1 = addDelay(&scene, QPointF(220, 0));
    NodeBase *m2 = addDelay(&scene, QPointF(440, 0));
    NodeBase *m3 = addDelay(&scene, QPointF(660, 0));
    QVERIFY(gen && m1 && m2 && m3);

    // <2 个算子
    selectOnly(&scene, { m1 });
    QString err;
    QVERIFY(!scene.defineSubFlowFromSelection(QStringLiteral("S1"), &err));
    QVERIFY(err.contains(QStringLiteral("2 个算子")));

    // 正常定义（无任何外部连线的两节点链）
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    selectOnly(&scene, { m1, m2 });
    QCOMPARE(scene.selectedNodes().size(), 2);   // 探针：选择是否生效
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("S1"), &err), qPrintable(err));
    QCOMPARE(scene.subFlows().size(), 1);

    // 重名
    selectOnly(&scene, { m1, m2 });
    QVERIFY(!scene.defineSubFlowFromSelection(QStringLiteral("S1"), &err));
    QVERIFY(err.contains(QStringLiteral("已存在")));

    // 成员已属于其它子流程
    selectOnly(&scene, { m2, m3 });
    QVERIFY(!scene.defineSubFlowFromSelection(QStringLiteral("S2"), &err));
    QVERIFY(err.contains(QStringLiteral("已属于子流程")));

    // 入口/出口不唯一：两个互不相连、且都不属于任何定义的算子
    NodeBase *m4 = addDelay(&scene, QPointF(880, 0));
    QVERIFY(m4);
    selectOnly(&scene, { m3, m4 });
    QVERIFY(!scene.defineSubFlowFromSelection(QStringLiteral("S3"), &err));
    QVERIFY(err.contains(QStringLiteral("不唯一")));

    // 跨边界连线：成员与成员外算子相连
    QVERIFY(scene.createConnection(gen->outputPorts().first(), m3->inputPorts().first(), true));
    selectOnly(&scene, { m3, m4 });
    QVERIFY(!scene.defineSubFlowFromSelection(QStringLiteral("S4"), &err));
    QVERIFY(err.contains(QStringLiteral("边界不允许连线")));
}

void SubFlowTest::testDefJsonRoundTrip()
{
    FlowScene scene;
    NodeBase *m1 = addDelay(&scene, QPointF(0, 0));
    NodeBase *m2 = addDelay(&scene, QPointF(220, 0));
    QVERIFY(m1 && m2);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("预处理"), &err), qPrintable(err));

    const QJsonObject extras = scene.extrasToJson();
    const QJsonArray arr = extras.value(QStringLiteral("subFlows")).toArray();
    QCOMPARE(arr.size(), 1);
    const QJsonObject o = arr.first().toObject();
    QCOMPARE(o.value(QStringLiteral("name")).toString(), QStringLiteral("预处理"));
    QCOMPARE(o.value(QStringLiteral("members")).toArray().size(), 2);
    QCOMPARE(o.value(QStringLiteral("input")).toInt(), m1->moduleId());
    QCOMPARE(o.value(QStringLiteral("output")).toInt(), m2->moduleId());

    // 往返：新场景恢复同名同成员定义
    FlowScene scene2;
    scene2.extrasFromJson(extras);
    QCOMPARE(scene2.subFlows().size(), 1);
    const SubFlowDef restored = scene2.subFlowByName(QStringLiteral("预处理"));
    QVERIFY(restored.isValid());
    // 成员顺序取自 selectedItems()（无序），按集合比较；入口/出口是显式 id
    const QSet<int> restoredSet(restored.members.cbegin(), restored.members.cend());
    QCOMPARE(restoredSet, QSet<int>({ m1->moduleId(), m2->moduleId() }));
    QCOMPARE(restored.input, m1->moduleId());
    QCOMPARE(restored.output, m2->moduleId());

    // 删除定义（画布算子保留；再删 = 名字不存在）
    QVERIFY(scene.removeSubFlow(QStringLiteral("预处理")));
    QVERIFY(scene.subFlows().isEmpty());
    QVERIFY(!scene.removeSubFlow(QStringLiteral("预处理")));
    QCOMPARE(scene.nodes().size(), 2);
}

void SubFlowTest::testExecutionEndToEnd()
{
    FlowScene scene;
    // 主图：gen(42) → caller → sink；子流程成员：m1 → m2（与主图无连线）
    NodeBase *gen = addFormula(&scene, QStringLiteral("42"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("预处理"), QPointF(220, 0));
    NodeBase *sink = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 0));
    NodeBase *m1 = addDelay(&scene, QPointF(0, 220));
    NodeBase *m2 = addDelay(&scene, QPointF(220, 220));
    QVERIFY(gen && caller && sink && m1 && m2);
    connectNodes(&scene, gen, caller);
    connectNodes(&scene, caller, sink);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));

    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("预处理"), &err), qPrintable(err));

    // 旧链与计划后端必须给出同一结果：成员被主遍历跳过、由调用点内联各执行恰一遍。
    for (const bool planDriven : {false, true}) {
        const RoundResult r = runOneRound(&scene, planDriven);

        // 成员被主遍历跳过、由调用点内联各执行恰一遍；主图 3 + 成员 2 = 5 次成功执行
        // （若成员被主遍历重复执行，okRuns 会多出 2 —— 调度互斥的硬指标）
        QVERIFY2(r.okRuns == 5,
                 qPrintable(QStringLiteral("planDriven=%1 okRuns=%2").arg(planDriven).arg(r.okRuns)));
        QVERIFY(r.lastByNode.value(caller->fullName()));
        QVERIFY(r.lastByNode.value(m1->fullName()));
        QVERIFY(r.lastByNode.value(m2->fullName()));
        QVERIFY2(r.errors.isEmpty(), qPrintable(r.errors.join(QStringLiteral("\n"))));

        // 出口结果 → 调用点输出端口 0 → 下游
        QVERIFY(qAbs(readOutNumber(caller) - 42.0) < 1e-9);
    }
}

void SubFlowTest::testMemberInputPropagationMinimal()
{
    // 最小隔离用例（不含循环）：入口成员用 p0*2、出口成员用 p0+1。
    // 入口喂 10 ⇒ m1=20 ⇒ m2=21 ⇒ 调用点输出应为 21。
    // 若输出为 NaN/旧值 ⇒ 入口映射或出口取值有问题；若成员报缺 p0 ⇒ p0 语义/端口注入问题。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *gen = addFormula(&scene, QStringLiteral("10"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("传播链"), QPointF(220, 0));
        NodeBase *sink = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 0));
        NodeBase *m1 = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(0, 220));
        NodeBase *m2 = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(220, 220));
        QVERIFY(gen && caller && sink && m1 && m2);
        connectNodes(&scene, gen, caller);
        connectNodes(&scene, caller, sink);
        QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));

        selectOnly(&scene, { m1, m2 });
        QString err;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("传播链"), &err), qPrintable(err));

        const RoundResult r = runOneRound(&scene, planDriven);
        QVERIFY2(r.errors.isEmpty(), qPrintable(QStringLiteral("planDriven=%1 errors=%2")
                                                    .arg(planDriven).arg(r.errors.join(QStringLiteral("|")))));
        QVERIFY2(r.lastByNode.value(m1->fullName(), false), "入口成员未成功执行（可能缺 p0）");
        QVERIFY2(r.lastByNode.value(m2->fullName(), false), "出口成员未成功执行（可能缺 p0）");
        const double callerOut = readOutNumber(caller);
        QVERIFY2(qAbs(callerOut - 21.0) < 1e-9,
                 qPrintable(QStringLiteral("planDriven=%1 成员传播结果=%2，期望 21（隔离：入口映射/出口取值 vs p0 语义）")
                                .arg(planDriven).arg(callerOut, 0, 'f', 6)));
        QVERIFY2(qAbs(readOutNumber(sink) - 21.0) < 1e-9, "下游未拿到调用点传播的 21");
    }
}

void SubFlowTest::testSubFlowWithNestedLoopPropagates()
{
    // 子流程内含循环的成员调度（OP-032 剩余项）：
    // 成员 m1(p0+7) 是入口、innerLoop(LoopNode) 是中间成员、body(DelayNode) 是循环体与出口。
    // v1 口径：LoopNode 输出 HImage，不向循环体传数值；循环体用 DelayNode 只验证调度次数，
    // 子流程出口取 m1 的数值（body 若输出空则回落到缓存中的 m1 值——见下断言）。
    // 本用例证明：循环体存在不破坏入口成员数值传播，且循环体每迭代恰执行一次
    // （exec-20261207-07 修复重复调度后，loopCount=2 ⇒ 严格 2 次）。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *gen = addFormula(&scene, QStringLiteral("7"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("嵌套循环"), QPointF(220, 0));
        NodeBase *sink = addDelay(&scene, QPointF(440, 0));
        NodeBase *m1 = addFormula(&scene, QStringLiteral("p0 + 7"), QPointF(0, 220));
        NodeBase *innerLoop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(160, 220));
        NodeBase *body = addDelay(&scene, QPointF(340, 220));
        QVERIFY(gen && caller && sink && m1 && innerLoop && body);
        innerLoop->setParam(QStringLiteral("loopCount"), 2);
        connectNodes(&scene, gen, caller);
        connectNodes(&scene, caller, sink);
        QVERIFY(scene.createConnection(m1->outputPorts().first(), innerLoop->inputPorts().first(), true));
        QVERIFY(scene.createConnection(innerLoop->outputPorts().first(),
                                       body->inputPorts().first(), true));

        selectOnly(&scene, { m1, innerLoop, body });
        QString err;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("嵌套循环"), &err), qPrintable(err));

        const RoundResult r = runOneRound(&scene, planDriven);
        QVERIFY2(r.errors.isEmpty(), qPrintable(QStringLiteral("planDriven=%1 errors=%2")
                                                    .arg(planDriven).arg(r.errors.join(QStringLiteral("|")))));
        // EXEC-20261207-07：循环体节点同时是子流程成员时，必须只由内层 LoopNode 调度
        // 恰好 2 次（旧实现还会被子流程成员遍历直调一次 ⇒ 3 次）
        QCOMPARE(r.runCounts.value(body->fullName()), 2);
        // 正常调度不是“执行后跳过”：成功执行后不得再发 skipped、清空结果态或置 aborted。
        QCOMPARE(r.subflowSchedulingSkips.value(body->fullName()), 0);
        QVERIFY2(!body->executionAborted(), "循环体成功执行后不得被补标为中止/跳过");
        QVERIFY2(r.lastByNode.value(m1->fullName(), false), "入口成员 m1 未执行");
        QVERIFY2(qAbs(readOutNumber(m1) - 14.0) < 1e-9, "入口成员数值传播应为 14");
    }
}

void SubFlowTest::testSubFlowInsideLoopRunsPerIteration()
{
    // OP-032 组合：循环体内的子流程调用。每次迭代调用一次，成员每迭代各执行一遍。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("循环预处理"), QPointF(220, 0));
        // 后级只用于计调度次数：延时节点容忍空输入（公式会因缺 p0 判失败）。
        NodeBase *sink = addDelay(&scene, QPointF(440, 0));
        NodeBase *m1 = addDelay(&scene, QPointF(0, 220));
        NodeBase *m2 = addDelay(&scene, QPointF(220, 220));
        QVERIFY(loop && caller && sink && m1 && m2);
        loop->setParam(QStringLiteral("loopCount"), 2);
        connectNodes(&scene, loop, caller);
        connectNodes(&scene, caller, sink);
        QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
        selectOnly(&scene, { m1, m2 });
        QString err;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("循环预处理"), &err), qPrintable(err));

        const RoundResult r = runOneRound(&scene, planDriven);
        QVERIFY2(r.errors.isEmpty(), qPrintable(r.errors.join(QStringLiteral("\n"))));
        // 2 次迭代：调用点与主图后级各 2 次，子流程成员各 2 次（每迭代一遍，不多不少）。
        QCOMPARE(r.runCounts.value(caller->fullName()), 2);
        QCOMPARE(r.runCounts.value(sink->fullName()), 2);
        QCOMPARE(r.runCounts.value(m1->fullName()), 2);
        QCOMPARE(r.runCounts.value(m2->fullName()), 2);
    }
}

// I 复核：executeUpTo/executeFrom 必须与 run() 同口径收集子流程定义，否则局部执行
// 走到调用点时恒报「子流程未定义」。
void SubFlowTest::testLocalExecutionCollectsSubFlowDefinitions()
{
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("42"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("局部预处理"), QPointF(220, 0));
    NodeBase *sink = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 0));
    NodeBase *m1 = addDelay(&scene, QPointF(0, 220));
    NodeBase *m2 = addDelay(&scene, QPointF(220, 220));
    QVERIFY(gen && caller && sink && m1 && m2);
    connectNodes(&scene, gen, caller);
    connectNodes(&scene, caller, sink);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("局部预处理"), &err), qPrintable(err));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    QStringList errors;
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&errors](const QString &msg) { errors << msg; }, Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("SubFlowLocalTest"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setFlowScene(&scene);
    exec->executeUpTo(sink);   // 同步局部执行，不跑整轮
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
    QVERIFY2(qAbs(readOutNumber(caller) - 42.0) < 1e-9,
             "局部执行必须能调用子流程并拿到出口结果");
    exec->setFlowScene(nullptr);
}

void SubFlowTest::testIncrementalExecutionInsideSubFlowUsesInternalTopology()
{
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("10"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("增量成员"), QPointF(220, 0));
    NodeBase *sink = addDelay(&scene, QPointF(440, 0));
    NodeBase *m1 = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(0, 220));
    NodeBase *m2 = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(220, 220));
    QVERIFY(gen && caller && sink && m1 && m2);
    connectNodes(&scene, gen, caller);
    connectNodes(&scene, caller, sink);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    // 同时使用文本参数引用：局部 executeUpTo(m2) 必须沿两种依赖带上 m1，
    // 且执行视图解析不能把正式表达式改写成常量。
    m2->setParam(QStringLiteral("expression"),
                 QStringLiteral("{%1.value} + 1").arg(m1->moduleId()));
    selectOnly(&scene, {m1, m2});
    QString error;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("增量成员"), &error),
             qPrintable(error));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    QHash<NodeBase *, int> localRuns;
    QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&localRuns](QPointer<NodeBase> node, bool ok, quint64) {
                             if (ok && node)
                                 ++localRuns[node.data()];
                         }, Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("SubFlowIncrementalTest"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setFlowScene(&scene);

    const RoundResult initial = runOneRound(&scene);
    QVERIFY(initial.errors.isEmpty());
    QCOMPARE(readOutNumber(m1), 20.0);
    QCOMPARE(readOutNumber(m2), 21.0);

    // 模拟入口已有本轮输入；局部重算 m2 时必须带上游 m1，而不是只跑 m2。
    m1->setInputData(0, gen->getOutputData(0));
    m1->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 3"));
    localRuns.clear();
    exec->executeUpTo(m2);
    QCOMPARE(readOutNumber(m1), 30.0);
    QCOMPARE(readOutNumber(m2), 31.0);
    QCOMPARE(localRuns.value(m1), 1);
    QCOMPARE(localRuns.value(m2), 1);
    QCOMPARE(localRuns.value(caller), 0);

    // 从 m1 重算下游必须沿子流程内部边包含 m2；主图调用点不被当作成员下游执行。
    m1->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 4"));
    localRuns.clear();
    exec->executeFrom(m1);
    QCOMPARE(readOutNumber(m1), 40.0);
    QCOMPARE(readOutNumber(m2), 41.0);
    QCOMPARE(localRuns.value(m1), 1);
    QCOMPARE(localRuns.value(m2), 1);
    QCOMPARE(localRuns.value(caller), 0);

    // 对外部调用点“执行到此”仍执行调用点本身，并由它内联完整子流程一次。
    localRuns.clear();
    exec->executeUpTo(caller);
    QCOMPARE(localRuns.value(caller), 1);
    QCOMPARE(localRuns.value(m1), 1);
    QCOMPARE(localRuns.value(m2), 1);
    QCOMPARE(localRuns.value(sink), 0);

    exec->setFlowScene(nullptr);
}

namespace {

QSharedPointer<DataObject> makeTestImage()
{
    HalconCpp::HImage image;
    HalconCpp::GenImageConst(&image, "byte", 8, 8);
    auto data = QSharedPointer<DataObject>::create();
    data->setHImage(image);
    return data;
}

/// 仅供条件子流程测试：产品节点遵循单可见输入约定，无法把 TRUE/FALSE 两支
/// 同时接到一个汇合节点。该测试节点提供两个真实输入，用于验证执行器对
/// 多入边汇合、未选分支清值和单进单出定义的处理，不进入产品注册表。
class TwoInputMergeProbeNode : public DelayNode
{
public:
    explicit TwoInputMergeProbeNode(QObject *parent = nullptr) : DelayNode(parent) {}

    void init() override
    {
        DelayNode::init();
        addInputPort(QStringLiteral("第二支路"), PortDataType::Any);
    }
};

void registerTwoInputMergeProbe()
{
    NodeRegistration registration;
    registration.id = QStringLiteral("TwoInputMergeProbeNode");
    registration.displayName = QStringLiteral("双输入汇合探针");
    registration.englishName = QStringLiteral("Two Input Merge Probe");
    registration.category = NodeBase::LOGIC;
    registration.group = QStringLiteral("测试");
    registration.factory = [](QObject *parent) -> NodeBase * {
        return new TwoInputMergeProbeNode(parent);
    };
    NodeRegistry::instance().registerNode(registration);
}

} // namespace

void SubFlowTest::testLocalExecutionSchedulesLoopBodyOncePerIteration()
{
    FlowScene scene;
    NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
    NodeBase *body = addDelay(&scene, QPointF(220, 0));
    QVERIFY(loop && body);
    loop->setParam(QStringLiteral("loopCount"), 2);
    body->setParam(QStringLiteral("delayMs"), 0);
    QVERIFY(scene.createConnection(loop->outputPorts().first(), body->inputPorts().first(), true));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    QHash<NodeBase *, int> runs;
    QHash<NodeBase *, int> skippedAfterRun;
    QStringList errors;
    QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                     [&runs](QPointer<NodeBase> node, bool ok, quint64) {
                         if (ok && node)
                             ++runs[node.data()];
                     }, Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                     [&runs, &skippedAfterRun](QPointer<NodeBase> node, const QString &, quint64) {
                         if (node && runs.value(node.data()) > 0)
                             ++skippedAfterRun[node.data()];
                     }, Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&errors](const QString &message) { errors << message; },
                     Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("LocalLoop"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setStatsLogIntervalMs(0);
    exec->setFlowScene(&scene);

    const auto verifyLoopRun = [&](const char *step) {
        QVERIFY2(errors.isEmpty(), qPrintable(QString::fromLatin1(step) + QLatin1Char(':')
                                              + errors.join(QStringLiteral("\n"))));
        QCOMPARE(runs.value(loop), 1);
        QCOMPARE(runs.value(body), 2);
        QCOMPARE(skippedAfterRun.value(loop), 0);
        QCOMPARE(skippedAfterRun.value(body), 0);
        QVERIFY2(!body->executionAborted(),
                 qPrintable(QString::fromLatin1(step)
                            + QStringLiteral("：循环体成功执行后不得被补标为跳过")));
    };

    loop->setInputData(0, makeTestImage());
    runs.clear();
    skippedAfterRun.clear();
    exec->executeFrom(loop);
    verifyLoopRun("executeFrom(loop)");

    loop->setInputData(0, makeTestImage());
    runs.clear();
    skippedAfterRun.clear();
    exec->executeUpTo(body);
    verifyLoopRun("executeUpTo(body)");

    // 终点是 LoopNode 本身时，执行一次循环节点也必须保持完整的循环语义。
    loop->setInputData(0, makeTestImage());
    runs.clear();
    skippedAfterRun.clear();
    exec->executeUpTo(loop);
    verifyLoopRun("executeUpTo(loop)");

    exec->setFlowScene(nullptr);
}

void SubFlowTest::testLocalExecutionInsideSubFlowLoopUsesInternalDependencies()
{
    FlowScene scene;
    NodeBase *caller = addCaller(&scene, QStringLiteral("局部循环子流程"), QPointF(0, 0));
    NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 220));
    NodeBase *body = addDelay(&scene, QPointF(220, 220));
    QVERIFY(caller && loop && body);
    loop->setParam(QStringLiteral("loopCount"), 2);
    body->setParam(QStringLiteral("delayMs"), 0);
    QVERIFY(scene.createConnection(loop->outputPorts().first(), body->inputPorts().first(), true));
    selectOnly(&scene, {loop, body});
    QString definitionError;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("局部循环子流程"), &definitionError),
             qPrintable(definitionError));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    QHash<NodeBase *, int> runs;
    QHash<NodeBase *, int> skippedAfterRun;
    QStringList errors;
    QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                     [&runs](QPointer<NodeBase> node, bool ok, quint64) {
                         if (ok && node)
                             ++runs[node.data()];
                     }, Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                     [&runs, &skippedAfterRun](QPointer<NodeBase> node, const QString &, quint64) {
                         if (node && runs.value(node.data()) > 0)
                             ++skippedAfterRun[node.data()];
                     }, Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&errors](const QString &message) { errors << message; },
                     Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("LocalSubFlowLoop"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setStatsLogIntervalMs(0);
    exec->setFlowScene(&scene);

    caller->setInputData(0, makeTestImage());
    exec->executeUpTo(caller);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
    QCOMPARE(runs.value(caller), 1);
    QCOMPARE(runs.value(loop), 1);
    QCOMPARE(runs.value(body), 2);
    QCOMPARE(skippedAfterRun.value(body), 0);

    // 成员级局部执行：循环保留集合包含 body，executeLoop 已完成两次迭代；
    // 拓扑遍历不得再把 body 当作普通成员直调一次。
    loop->setInputData(0, makeTestImage());
    runs.clear();
    skippedAfterRun.clear();
    exec->executeFrom(loop);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
    QCOMPARE(runs.value(caller), 0);
    QCOMPARE(runs.value(loop), 1);
    QCOMPARE(runs.value(body), 2);
    QCOMPARE(skippedAfterRun.value(body), 0);

    loop->setInputData(0, makeTestImage());
    runs.clear();
    skippedAfterRun.clear();
    exec->executeUpTo(body);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
    QCOMPARE(runs.value(caller), 0);
    QCOMPARE(runs.value(loop), 1);
    QCOMPARE(runs.value(body), 2);
    QCOMPARE(skippedAfterRun.value(body), 0);

    exec->setFlowScene(nullptr);
}

void SubFlowTest::testSubFlowConditionalBranchesStayInactiveAcrossRunsAndLocalExecution()
{
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *caller = addCaller(&scene, QStringLiteral("条件子流程"), QPointF(0, 0));
        NodeBase *condition = addNodeById(&scene, QStringLiteral("ConditionNode"), QPointF(0, 220));
        NodeBase *trueBranch = addFormula(&scene, QStringLiteral("11"), QPointF(240, 120));
        NodeBase *falseBranch = addFormula(&scene, QStringLiteral("22"), QPointF(240, 320));
        NodeBase *merge = addNodeById(&scene, QStringLiteral("TwoInputMergeProbeNode"),
                                      QPointF(480, 220));
        QVERIFY(caller && condition && trueBranch && falseBranch && merge);
        condition->setParam(QStringLiteral("condition"), true);
        QVERIFY(scene.createConnection(condition->outputPorts().value(1),
                                       trueBranch->inputPorts().first(), true));
        QVERIFY(scene.createConnection(condition->outputPorts().value(2),
                                       falseBranch->inputPorts().first(), true));
        QVERIFY(scene.createConnection(trueBranch->outputPorts().first(),
                                       merge->inputPorts().first(), true));
        QVERIFY(scene.createConnection(falseBranch->outputPorts().first(),
                                       merge->inputPorts().value(1), true));
        selectOnly(&scene, {condition, trueBranch, falseBranch, merge});
        QString definitionError;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("条件子流程"), &definitionError),
                 qPrintable(definitionError));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("SubFlowConditional"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);
        QStringList errors;
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);

        QHash<NodeBase *, int> successfulRuns;
        QHash<NodeBase *, int> branchSkips;
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&successfulRuns](QPointer<NodeBase> node, bool ok, quint64) {
                             if (ok && node)
                                 ++successfulRuns[node.data()];
                         }, Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                         [&branchSkips](QPointer<NodeBase> node, const QString &reason, quint64) {
                             if (node && reason == QStringLiteral("分支未激活"))
                                 ++branchSkips[node.data()];
                         }, Qt::DirectConnection);

        const auto resetCounters = [&] {
            successfulRuns.clear();
            branchSkips.clear();
            errors.clear();
        };
        const auto verifySelected = [&](bool expectedTrue, const QString &step) {
            NodeBase *selected = expectedTrue ? trueBranch : falseBranch;
            NodeBase *rejected = expectedTrue ? falseBranch : trueBranch;
            QVERIFY2(errors.isEmpty(), qPrintable(step + QStringLiteral("：")
                                                  + errors.join(QStringLiteral("\n"))));
            QCOMPARE(successfulRuns.value(condition), 1);
            QCOMPARE(successfulRuns.value(selected), 1);
            QCOMPARE(successfulRuns.value(rejected), 0);
            QCOMPARE(branchSkips.value(rejected), 1);
            QVERIFY2(!rejected->getOutputData(0),
                     qPrintable(step + QStringLiteral("：未选支路不得保留输出")));
            QVERIFY2(!rejected->executionAborted() || branchSkips.value(rejected) > 0,
                     qPrintable(step + QStringLiteral("：未选支路应处于明确的跳过状态")));
        };

        caller->setInputData(0, makeTestImage());
        exec->executeUpTo(caller);
        verifySelected(true, QStringLiteral("整段调用计划后端=%1").arg(planDriven));

        // 切换条件后再次调用：上一轮选中的 TRUE 本轮必须被清空并跳过，不能沿用旧值。
        condition->setParam(QStringLiteral("condition"), false);
        caller->setInputData(0, makeTestImage());
        resetCounters();
        exec->executeUpTo(caller);
        verifySelected(false, QStringLiteral("切换 FALSE 后计划后端=%1").arg(planDriven));

        // 成员级“执行到此”从入口条件开始，也必须重建同一套分支激活集合。
        condition->setParam(QStringLiteral("condition"), true);
        resetCounters();
        exec->executeUpTo(merge);
        verifySelected(true, QStringLiteral("成员 executeUpTo(merge) 计划后端=%1").arg(planDriven));

        exec->setFlowScene(nullptr);
    }
}

void SubFlowTest::testTwoCallersIsolation()
{
    FlowScene scene;
    NodeBase *genA = addFormula(&scene, QStringLiteral("11"), QPointF(0, 0));
    NodeBase *callerA = addCaller(&scene, QStringLiteral("共享段"), QPointF(220, 0));
    NodeBase *sinkA = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 0));
    NodeBase *genB = addFormula(&scene, QStringLiteral("22"), QPointF(0, 220));
    NodeBase *callerB = addCaller(&scene, QStringLiteral("共享段"), QPointF(220, 220));
    NodeBase *sinkB = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 220));
    NodeBase *m1 = addDelay(&scene, QPointF(0, 440));
    NodeBase *m2 = addDelay(&scene, QPointF(220, 440));
    QVERIFY(genA && callerA && sinkA && genB && callerB && sinkB && m1 && m2);
    connectNodes(&scene, genA, callerA);
    connectNodes(&scene, callerA, sinkA);
    connectNodes(&scene, genB, callerB);
    connectNodes(&scene, callerB, sinkB);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));

    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("共享段"), &err), qPrintable(err));

    const RoundResult r = runOneRound(&scene);

    // 主图 6 次执行 + 成员被两个调用点各内联一遍（2×2）= 10
    QCOMPARE(r.okRuns, 10);
    QVERIFY(r.errors.isEmpty());
    // 隔离：两个调用点各拿各的结果（同一组成员，互不污染）
    QVERIFY(qAbs(readOutNumber(callerA) - 11.0) < 1e-9);
    QVERIFY(qAbs(readOutNumber(callerB) - 22.0) < 1e-9);
}

void SubFlowTest::testSharedUpstreamTwoCallersConvergeInPlanMode()
{
    // 复杂 DAG：同一上游 → 两个共享子流程调用点 → 双输入汇合节点。
    // 同一组成员会被两个调用点各内联一次，但主拓扑不得再把成员/调用点重复调度。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *source = addFormula(&scene, QStringLiteral("5"), QPointF(0, 0));
        NodeBase *callerA = addCaller(&scene, QStringLiteral("共享汇合段"), QPointF(220, -100));
        NodeBase *callerB = addCaller(&scene, QStringLiteral("共享汇合段"), QPointF(220, 140));
        NodeBase *merge = addNodeById(&scene, QStringLiteral("TwoInputMergeProbeNode"),
                                       QPointF(500, 0));
        NodeBase *m1 = addDelay(&scene, QPointF(0, 380));
        NodeBase *m2 = addDelay(&scene, QPointF(220, 380));
        QVERIFY(source && callerA && callerB && merge && m1 && m2);
        QVERIFY(scene.createConnection(source->outputPorts().first(),
                                       callerA->inputPorts().first(), true));
        QVERIFY(scene.createConnection(source->outputPorts().first(),
                                       callerB->inputPorts().first(), true));
        QVERIFY(scene.createConnection(callerA->outputPorts().first(),
                                       merge->inputPorts().at(0), true));
        QVERIFY(scene.createConnection(callerB->outputPorts().first(),
                                       merge->inputPorts().at(1), true));
        QVERIFY(scene.createConnection(m1->outputPorts().first(),
                                       m2->inputPorts().first(), true));
        selectOnly(&scene, {m1, m2});
        QString definitionError;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("共享汇合段"), &definitionError),
                 qPrintable(definitionError));

        const RoundResult result = runOneRound(&scene, planDriven);
        QVERIFY2(result.errors.isEmpty(),
                 qPrintable(QStringLiteral("plan=%1 errors=%2")
                                .arg(planDriven).arg(result.errors.join(';'))));
        QCOMPARE(result.runCounts.value(source->fullName()), 1);
        QCOMPARE(result.runCounts.value(callerA->fullName()), 1);
        QCOMPARE(result.runCounts.value(callerB->fullName()), 1);
        QCOMPARE(result.runCounts.value(merge->fullName()), 1);
        QCOMPARE(result.runCounts.value(m1->fullName()), 2);
        QCOMPARE(result.runCounts.value(m2->fullName()), 2);
        QCOMPARE(result.subflowSchedulingSkips.value(m1->fullName()), 0);
        QCOMPARE(result.subflowSchedulingSkips.value(m2->fullName()), 0);
    }
}

void SubFlowTest::testRecursionRejected()
{
    FlowScene scene;
    // A：innerAB → mA；B：innerBA → mB；innerAB 调 B、innerBA 调 A（环）
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *callerA = addCaller(&scene, QStringLiteral("A"), QPointF(220, 0));
    NodeBase *innerAB = addCaller(&scene, QStringLiteral("B"), QPointF(0, 220));
    NodeBase *mA = addDelay(&scene, QPointF(220, 220));
    NodeBase *innerBA = addCaller(&scene, QStringLiteral("A"), QPointF(0, 440));
    NodeBase *mB = addDelay(&scene, QPointF(220, 440));
    QVERIFY(gen && callerA && innerAB && mA && innerBA && mB);
    connectNodes(&scene, gen, callerA);
    QVERIFY(scene.createConnection(innerAB->outputPorts().first(),
                                   mA->inputPorts().first(), true));
    QVERIFY(scene.createConnection(innerBA->outputPorts().first(),
                                   mB->inputPorts().first(), true));

    selectOnly(&scene, { innerAB, mA });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("A"), &err), qPrintable(err));
    selectOnly(&scene, { innerBA, mB });
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("B"), &err), qPrintable(err));

    const RoundResult r = runOneRound(&scene);

    // 递归被拒绝：调用点失败，错误链里明确写"递归"
    QVERIFY(!r.lastByNode.value(callerA->fullName()));
    bool hasRecursionError = false;
    for (const QString &e : r.errors)
        if (e.contains(QStringLiteral("递归")))
            hasRecursionError = true;
    QVERIFY(hasRecursionError);
}

void SubFlowTest::testUndefinedRejected()
{
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("不存在"), QPointF(220, 0));
    QVERIFY(gen && caller);
    connectNodes(&scene, gen, caller);

    const RoundResult r = runOneRound(&scene);

    QVERIFY(!r.lastByNode.value(caller->fullName()));
    bool hasUndefinedError = false;
    for (const QString &e : r.errors)
        if (e.contains(QStringLiteral("未定义")))
            hasUndefinedError = true;
    QVERIFY(hasUndefinedError);

    // 局部“执行到此”不能因为不走 worker 轮末汇总就吞掉未定义错误。
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowName(QStringLiteral("LocalUndefinedSubFlow"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setStatsLogIntervalMs(0);
    exec->setFlowScene(&scene);
    QStringList localErrors;
    bool callerSucceeded = false;
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&localErrors](const QString &message) { localErrors << message; },
                     Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                     [&callerSucceeded, caller](QPointer<NodeBase> node, bool ok, quint64) {
                         if (node == caller && ok)
                             callerSucceeded = true;
                     }, Qt::DirectConnection);
    exec->executeUpTo(caller);
    QVERIFY2(localErrors.join('\n').contains(QStringLiteral("未定义")),
             qPrintable(localErrors.join('\n')));
    QVERIFY(!callerSucceeded);
    exec->setFlowScene(nullptr);
}

// A5 口径（有执行器侧）：子流程没有喂入时，调用点允许绿灯，但**不得凭空造数据**。
// 与 DelayNode 的空载豁免同族（时间门控/透传：没有可传的东西 ⇒ 空就是诚实结果）。
// 这条同时挡两个方向：把豁免改成"空载必红"会在这里变红；把空输出填成上一轮残留值也会变红。
void SubFlowTest::testUnfedSubFlowCallerStaysGreenAndEmpty()
{
    FlowScene scene;
    // 调用点故意**不接上游**：唯一能让它"成功却零产出"的就是这条无喂入路径
    NodeBase *caller = addCaller(&scene, QStringLiteral("空转段"), QPointF(0, 0));
    NodeBase *m1 = addDelay(&scene, QPointF(0, 220));
    NodeBase *m2 = addDelay(&scene, QPointF(220, 220));
    QVERIFY(caller && m1 && m2);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));

    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("空转段"), &err), qPrintable(err));

    const RoundResult r = runOneRound(&scene);

    qDebug().noquote()
        << QStringLiteral("A5-SUBFLOW caller=%1 member1=%2 member2=%3 outputEmpty=%4 errors=%5")
               .arg(r.lastByNode.value(caller->fullName()) ? QStringLiteral("green") : QStringLiteral("red"))
               .arg(r.lastByNode.value(m1->fullName()) ? QStringLiteral("green") : QStringLiteral("red"))
               .arg(r.lastByNode.value(m2->fullName()) ? QStringLiteral("green") : QStringLiteral("red"))
               .arg(caller->getOutputData(0).isNull() ? QStringLiteral("true") : QStringLiteral("false"))
               .arg(r.errors.size());

    QVERIFY2(r.errors.isEmpty(), qPrintable(r.errors.join(QStringLiteral(" | "))));
    QVERIFY2(r.lastByNode.value(caller->fullName()),
             "无喂入的子流程调用点被判失败：豁免被改坏了（延时段空转是合法用法）");
    QVERIFY2(caller->getOutputData(0).isNull(),
             "无喂入的子流程调用点吐出了数据对象（凭空结果 / 上一轮残留）");
}

// 出入口恰好落在循环体里时必须显式报"定义损坏"（2026-10-25 复核 P3-8）。
// 构造：先定义子流程（此时 A/B 无外部连线）→ 再把这段挂到 LoopNode 下面（用户完全可能这么改）。
// 轮首收集成员时 A/B 因"让位给循环体"被过滤，若入口/出口也在其中而代码不判坏，
// m_subFlowIOs 仍指向循环体节点 ⇒ 喂进去的数据被循环调度覆盖、出口读到上一轮旧值。
void SubFlowTest::testLoopBodyOverlapIsReportedBroken()
{
    FlowScene scene;
    NodeBase *a = addDelay(&scene, QPointF(0, 220));
    NodeBase *b = addDelay(&scene, QPointF(220, 220));
    QVERIFY(a && b);
    QVERIFY(scene.createConnection(a->outputPorts().first(), b->inputPorts().first(), true));

    selectOnly(&scene, { a, b });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("循环体段"), &err), qPrintable(err));

    // 定义之后再把这段挂到循环体下面（这时 A 有了成员外的入边——定义时校验已过）
    NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 440));
    QVERIFY2(loop, "构造失败：拿不到 LoopNode");
    loop->setParam(QStringLiteral("loopCount"), 1);
    QVERIFY(scene.createConnection(loop->outputPorts().first(), a->inputPorts().first(), true));

    // 循环外放一个调用点（不和循环体连边，否则它自己也会被算作循环体）
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 660));
    NodeBase *caller = addCaller(&scene, QStringLiteral("循环体段"), QPointF(220, 660));
    QVERIFY(gen && caller);
    connectNodes(&scene, gen, caller);

    const RoundResult r = runOneRound(&scene);

    QVERIFY(!r.lastByNode.value(caller->fullName()));
    bool hasBroken = false;
    for (const QString &e : r.errors) {
        if (e.contains(QStringLiteral("定义损坏")))
            hasBroken = true;
    }
    QVERIFY2(hasBroken,
             qPrintable(QStringLiteral("出入口落在循环体里时没有报定义损坏（P3-8）：%1")
                            .arg(r.errors.join(QStringLiteral(" | ")))));
}

QTEST_MAIN(SubFlowTest)
#include "subflow_test.moc"
