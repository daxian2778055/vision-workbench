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
#include <opencv2/core.hpp>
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
    void testLoopDrivenReferencesInsideConditionalSubFlow();
    void testLoopPassesThroughWithoutImage();
    void testFailedControlNodeDoesNotDriveDownstream();
    void testCallerStateTracksFailureAndSuccess();
    void testFailedControlNodeLocalExecutionStopsDownstream();
    void testLocalExecutionCollectsSubFlowDefinitions();
    void testIncrementalExecutionInsideSubFlowUsesInternalTopology();
    void testSubFlowMemberOrderUsesSubscriptionDependencies();
    void testSubFlowMemberOrderUsesLogicalInputBindings();
    void testLocalExecutionSchedulesLoopBodyOncePerIteration();
    void testLocalExecutionInsideSubFlowLoopUsesInternalDependencies();
    void testSubFlowConditionalBranchesStayInactiveAcrossRunsAndLocalExecution();
    void testSubFlowCallInsideConditionalBranchWithinLoop();
    void testTwoCallersIsolation();
    void testSharedUpstreamTwoCallersConvergeInPlanMode();
    void testValidNestedSubFlowsExecuteAndRecompute();
    void testNestedLoopSubFlowReadsEnclosingLoopIterations();
    void testRecursionRejected();
    void testRecursionRejectedInLocalExecution();
    void testDeepNestingRejected();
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

bool overrideSubFlowMemberOrder(FlowScene *scene, const QString &name,
                                const QList<int> &memberIds)
{
    QJsonObject extras = scene->extrasToJson();
    QJsonArray definitions = extras.value(QStringLiteral("subFlows")).toArray();
    bool found = false;
    for (int i = 0; i < definitions.size(); ++i) {
        QJsonObject definition = definitions.at(i).toObject();
        if (definition.value(QStringLiteral("name")).toString() != name)
            continue;
        QJsonArray members;
        for (int id : memberIds)
            members.append(id);
        definition.insert(QStringLiteral("members"), members);
        definitions.replace(i, definition);
        found = true;
        break;
    }
    if (!found)
        return false;
    extras.insert(QStringLiteral("subFlows"), definitions);
    scene->extrasFromJson(extras);
    return true;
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
QSharedPointer<DataObject> makeTestImage();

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
    // v1 口径：LoopNode 输出 ImageFrame，不向循环体传数值；循环体用 DelayNode 只验证调度次数，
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

void SubFlowTest::testLoopDrivenReferencesInsideConditionalSubFlow()
{
    // 组合：外层 Loop(2) → 共享子流程调用点；子流程内部又有 TRUE/FALSE 分支，
    // 且入口/选中支路通过文本引用读取外层 Loop.iteration。每次调用都必须：
    // 1) 重新解析体外引用，不能沿用第一次迭代的 1；
    // 2) 重建分支激活集合，未选支路不能因上一调用或拓扑预激活而执行；
    // 3) 调用点、入口、条件、选中支路各 2 次，未选支路 0 次。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("迭代条件段"), QPointF(220, 0));
        QVERIFY(loop && caller);
        loop->setParam(QStringLiteral("loopCount"), 2);
        loop->setInputData(0, makeTestImage());   // 覆盖“循环节点透传真实图像”的路径；空载合法性见 testLoopPassesThroughWithoutImage
        connectNodes(&scene, loop, caller);

        NodeBase *entry = addFormula(&scene, QStringLiteral("1"), QPointF(0, 220));
        NodeBase *condition = addNodeById(&scene, QStringLiteral("ConditionNode"),
                                          QPointF(220, 220));
        NodeBase *trueBranch = addFormula(&scene, QStringLiteral("11"), QPointF(440, 140));
        NodeBase *falseBranch = addFormula(&scene, QStringLiteral("22"), QPointF(440, 320));
        NodeBase *merge = addNodeById(&scene, QStringLiteral("TwoInputMergeProbeNode"),
                                      QPointF(680, 220));
        QVERIFY(entry && condition && trueBranch && falseBranch && merge);

        // 入口没有来自子流程成员的输入边，体外引用使其在每次调用中成为边界节点。
        entry->setParam(QStringLiteral("expression"),
                        QStringLiteral("{%1.iteration}").arg(loop->moduleId()));
        trueBranch->setParam(QStringLiteral("expression"),
                             QStringLiteral("{%1.iteration} + 10").arg(loop->moduleId()));
        falseBranch->setParam(QStringLiteral("expression"),
                              QStringLiteral("{%1.iteration} + 20").arg(loop->moduleId()));
        condition->setParam(QStringLiteral("condition"), true);
        QVERIFY(scene.createConnection(entry->outputPorts().first(),
                                      condition->inputPorts().first(), true));
        QVERIFY(scene.createConnection(condition->outputPorts().value(1),
                                       trueBranch->inputPorts().first(), true));
        QVERIFY(scene.createConnection(condition->outputPorts().value(2),
                                       falseBranch->inputPorts().first(), true));
        QVERIFY(scene.createConnection(trueBranch->outputPorts().first(),
                                       merge->inputPorts().at(0), true));
        QVERIFY(scene.createConnection(falseBranch->outputPorts().first(),
                                       merge->inputPorts().at(1), true));
        selectOnly(&scene, {entry, condition, trueBranch, falseBranch, merge});
        QString definitionError;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("迭代条件段"), &definitionError),
                 qPrintable(definitionError));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("LoopDrivenConditionalSubFlow"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);
        QStringList errors;
        QList<double> entryValues;
        QList<double> selectedValues;
        int falseRuns = 0;
        int falseSkips = 0;
        int falseBranchAllSkips = 0;   // 任意原因：同一节点每轮只应跳过一次（F2）
        bool secondRound = false;
        int trueRunsSecondRound = 0;
        int trueSkipsSecondRound = 0;
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&](NodeBase *node, bool ok, quint64) {
                             if (!ok)
                                 return;
                             if (node == entry) {
                                 entryValues.append(readOutNumber(entry));
                             } else if (node == trueBranch) {
                                 selectedValues.append(readOutNumber(trueBranch));
                                 if (secondRound)
                                     ++trueRunsSecondRound;
                             } else if (node == falseBranch) {
                                 ++falseRuns;
                             }
                         }, Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                         [&](NodeBase *node, const QString &reason, quint64) {
                             if (node == falseBranch) {
                                 ++falseBranchAllSkips;
                                 if (reason == QStringLiteral("分支未激活"))
                                     ++falseSkips;
                             }
                         }, Qt::DirectConnection);

        const auto runRound = [&] {
            exec->startExecution();
            QVERIFY2(exec->wait(15000), "循环内条件子流程未在时限内结束");
            QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
        };
        runRound();
        QCOMPARE(entryValues.size(), 2);
        QCOMPARE(selectedValues.size(), 2);
        QCOMPARE(entryValues.at(0), 1.0);
        QCOMPARE(entryValues.at(1), 2.0);
        QCOMPARE(selectedValues.at(0), 11.0);
        QCOMPARE(selectedValues.at(1), 12.0);
        QCOMPARE(falseRuns, 0);
        QCOMPARE(falseSkips, 2);
        // F2：未激活分支不得被二次记录（第二次会把原因覆盖成“由控制节点调度”）
        QCOMPARE(falseBranchAllSkips, falseSkips);
        QVERIFY(!falseBranch->getOutputData(0));

        // 第二轮切到 FALSE：上一轮 TRUE 支路必须清空并跳过，FALSE 支路执行两次。
        condition->setParam(QStringLiteral("condition"), false);
        secondRound = true;
        QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                         [&](NodeBase *node, const QString &reason, quint64) {
                             if (node == trueBranch && reason == QStringLiteral("分支未激活"))
                                 ++trueSkipsSecondRound;
                         }, Qt::DirectConnection);
        errors.clear();
        runRound();
        QCOMPARE(trueRunsSecondRound, 0);
        QCOMPARE(trueSkipsSecondRound, 2);
        QCOMPARE(falseRuns, 2);
        QVERIFY(!trueBranch->getOutputData(0));
        exec->setFlowScene(nullptr);
    }
}

void SubFlowTest::testLoopPassesThroughWithoutImage()
{
    // E5 回归：循环节点是控制结构，继承来的“输入图像”端口只是可选透传。
    // 漏掉 requiresInputImage() 覆写时，空载会被通用图像守卫判成“算子缺少输入图像”，
    // 而执行器仍按 loopCount 调度循环体——同一轮既报循环节点失败又产生循环体副作用，
    // 现场无法分辨“循环本身失败”与“循环体失败”。这里把两条口径同时钉住。
    {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        QVERIFY(loop);
        QVERIFY2(loop->execute(), "循环节点空载应透传成功（E5）");
        QVERIFY(loop->getParam(QStringLiteral("moduleStatus")).toBool());
        QVERIFY2(loop->getParam(QStringLiteral("lastError")).toString().isEmpty(),
                 qPrintable(loop->getParam(QStringLiteral("lastError")).toString()));
    }

    // 执行器同口径：没有任何图像输入时，循环节点成功一次，循环体按 loopCount 执行。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *body = addDelay(&scene, QPointF(220, 0));
        QVERIFY(loop && body);
        loop->setParam(QStringLiteral("loopCount"), 2);
        connectNodes(&scene, loop, body);

        const RoundResult r = runOneRound(&scene, planDriven);
        QVERIFY2(r.errors.isEmpty(), qPrintable(r.errors.join(QStringLiteral("\n"))));
        QCOMPARE(r.runCounts.value(loop->fullName()), 1);
        QCOMPARE(r.runCounts.value(body->fullName()), 2);
        QVERIFY(r.lastByNode.value(loop->fullName()));
    }
}

void SubFlowTest::testCallerStateTracksFailureAndSuccess()
{
    // 子流程调用点自定义 process() 不经过基类数据清场：
    // 失败轮必须写 moduleStatus=false + 具体 lastError 并清输出；
    // 同名子流程随后定义成功后必须恢复绿灯并清掉旧原因，结果正常传播。
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("9"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("稍后定义"), QPointF(220, 0));
    QVERIFY(gen && caller);
    connectNodes(&scene, gen, caller);

    // ① 未定义子流程：调用点判红、写原因、无输出（此时场景里只有主图两节点）
    const RoundResult failRound = runOneRound(&scene, false);
    QVERIFY2(!failRound.errors.isEmpty(), "未定义子流程必须报错");
    QVERIFY2(!failRound.lastByNode.value(caller->fullName(), true), "调用点必须判失败");
    QVERIFY2(!caller->getParam(QStringLiteral("moduleStatus")).toBool(),
             "失败调用点必须 moduleStatus=false");
    const QString failReason = caller->getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(failReason.contains(QStringLiteral("未定义")), qPrintable(failReason));
    QVERIFY2(!caller->getOutputData(0), "失败调用点不得残留输出");

    // ② 定义同名子流程后再次执行：恢复绿灯并清原因，结果 (9+1)*2=20 传播到输出
    NodeBase *m1 = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(0, 220));
    NodeBase *m2 = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(220, 220));
    QVERIFY(m1 && m2);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    selectOnly(&scene, { m1, m2 });
    QString err;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("稍后定义"), &err), qPrintable(err));
    const RoundResult okRound = runOneRound(&scene, false);
    QVERIFY2(okRound.errors.isEmpty(), qPrintable(okRound.errors.join(QStringLiteral("\n"))));
    QVERIFY2(okRound.lastByNode.value(caller->fullName(), false), "有效子流程调用应成功");
    QVERIFY2(caller->getParam(QStringLiteral("moduleStatus")).toBool(),
             "失败后成功必须恢复 moduleStatus=true");
    QVERIFY2(caller->getParam(QStringLiteral("lastError")).toString().isEmpty(),
             qPrintable(caller->getParam(QStringLiteral("lastError")).toString()));
    QVERIFY2(qAbs(readOutNumber(caller) - 20.0) < 1e-9, "子流程结果应传播为 (9+1)*2=20");
}

void SubFlowTest::testFailedControlNodeDoesNotDriveDownstream()
{
    // 可真实失败的控制节点：SubFlowNode 调用未定义子流程（成员缺失/改名同径）。
    // 核查两点：默认“失败即停”下下游不得产生副作用；关闭后允许下游继续尝试，
    // 但不得把失败节点的旧输出当输入。旧链与计划模式同口径。
    for (const bool planDriven : {false, true}) {
        for (const bool stopOnFailure : {true, false}) {
            FlowScene scene;
            NodeBase *caller = addCaller(&scene, QStringLiteral("不存在"), QPointF(0, 0));
            NodeBase *after = addDelay(&scene, QPointF(220, 0));
            QVERIFY(caller && after);
            connectNodes(&scene, caller, after);

            auto token = FlowExecutorToken::create(new FlowExecutor());
            FlowExecutor *exec = token->executor();
            exec->setFlowName(QStringLiteral("FailedControlNode"));
            exec->setFlowMode(FlowMode::SoftwareTrigger);
            exec->setPlanDrivenEnabled(planDriven);
            exec->setStopOnFailure(stopOnFailure);
            exec->setStatsLogIntervalMs(0);
            exec->setFlowScene(&scene);
            int callerRuns = 0;
            int callerFails = 0;
            int afterRuns = 0;
            QStringList errors;
            QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                             [&](NodeBase *node, bool ok) {
                                 if (node == caller) {
                                     ++callerRuns;
                                     if (!ok)
                                         ++callerFails;
                                 } else if (node == after && ok) {
                                     ++afterRuns;
                                 }
                             }, Qt::DirectConnection);
            QObject::connect(exec, &FlowExecutor::executionError, exec,
                             [&errors](const QString &message) { errors << message; },
                             Qt::DirectConnection);
            exec->startExecution();
            QVERIFY2(exec->wait(15000), "失败控制节点未在时限内结束");
            QCOMPARE(callerRuns, 1);
            QCOMPARE(callerFails, 1);
            QVERIFY2(errors.join(QStringLiteral("\n")).contains(QStringLiteral("未定义")),
                     qPrintable(errors.join(QStringLiteral("\n"))));
            if (stopOnFailure) {
                QCOMPARE(afterRuns, 0);   // 失败即停：下游不得执行，更不得产生新的副作用
            } else {
                QCOMPARE(afterRuns, 1);   // 继续策略：下游可尝试，但输入不能是失败节点旧输出
                QVERIFY(!after->getOutputData(0));
            }
            exec->setFlowScene(nullptr);
        }
    }

    // 循环体内真实失败：第一轮即停，后续迭代与循环体后继都不得执行。
    {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("不存在"), QPointF(220, 0));
        NodeBase *after = addDelay(&scene, QPointF(440, 0));
        QVERIFY(loop && caller && after);
        loop->setParam(QStringLiteral("loopCount"), 3);
        connectNodes(&scene, loop, caller);
        connectNodes(&scene, caller, after);

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("FailedControlNodeInLoop"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setStopOnFailure(true);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);
        int callerRuns = 0;
        int callerFails = 0;
        int afterRuns = 0;
        QStringList errors;
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&](NodeBase *node, bool ok) {
                             if (node == caller) {
                                 ++callerRuns;
                                 if (!ok)
                                     ++callerFails;
                             } else if (node == after && ok) {
                                 ++afterRuns;
                             }
                         }, Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);
        exec->startExecution();
        QVERIFY2(exec->wait(15000), "循环体内失败控制节点未在时限内结束");
        QCOMPARE(callerRuns, 1);
        QCOMPARE(callerFails, 1);
        QCOMPARE(afterRuns, 0);
        QVERIFY2(errors.join(QStringLiteral("\n")).contains(QStringLiteral("未定义")),
                 qPrintable(errors.join(QStringLiteral("\n"))));
        exec->setFlowScene(nullptr);
    }
}

void SubFlowTest::testFailedControlNodeLocalExecutionStopsDownstream()
{
    // 局部执行（执行到此/从指定算子执行）有自己的调度循环，必须与整轮同口径：
    // 控制节点真实失败后不得继续执行下游，也不得把半截子流程当成功。
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *caller = addCaller(&scene, QStringLiteral("局部失败"), QPointF(220, 0));
    NodeBase *after = addDelay(&scene, QPointF(440, 0));
    NodeBase *m1 = addFormula(&scene, QStringLiteral("p1"), QPointF(0, 220));   // 引用未接线的操作数 p1 ⇒ 成员失败
    NodeBase *m2 = addDelay(&scene, QPointF(220, 220));
    QVERIFY(gen && caller && after && m1 && m2);
    connectNodes(&scene, gen, caller);
    connectNodes(&scene, caller, after);
    QVERIFY(scene.createConnection(m1->outputPorts().first(), m2->inputPorts().first(), true));
    selectOnly(&scene, {m1, m2});
    QString definitionError;
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("局部失败"), &definitionError),
             qPrintable(definitionError));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowName(QStringLiteral("LocalFailedControlNode"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setStopOnFailure(true);
    exec->setStatsLogIntervalMs(0);
    exec->setFlowScene(&scene);
    int callerFails = 0;
    int afterRuns = 0;
    QStringList errors;
    QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                     [&](NodeBase *node, bool ok) {
                         if (node == caller && !ok)
                             ++callerFails;
                         else if (node == after && ok)
                             ++afterRuns;
                     }, Qt::DirectConnection);
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&errors](const QString &message) { errors << message; }, Qt::DirectConnection);

    // “执行到此”：上游含失败调用点，失败后不得再执行目标节点。
    exec->executeUpTo(after);
    QCOMPARE(callerFails, 1);
    QCOMPARE(afterRuns, 0);
    QVERIFY2(errors.join(QStringLiteral("\n")).contains(QStringLiteral("执行失败")),
             qPrintable(errors.join(QStringLiteral("\n"))));

    // “从指定算子执行”：以失败调用点为起点，同样不得继续下游，且必须上报原因。
    callerFails = 0;
    afterRuns = 0;
    errors.clear();
    exec->executeFrom(caller);
    QCOMPARE(callerFails, 1);
    QCOMPARE(afterRuns, 0);
    QVERIFY2(!errors.isEmpty(), "局部执行必须上报失败原因，不能静默停止");
    exec->setFlowScene(nullptr);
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
    const ImageFrame image(cv::Mat(8, 8, CV_8UC1, cv::Scalar(0)));
    auto data = QSharedPointer<DataObject>::create();
    data->setImage(image);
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

void SubFlowTest::testSubFlowMemberOrderUsesSubscriptionDependencies()
{
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *gen = addFormula(&scene, QStringLiteral("5"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("订阅排序"), QPointF(220, 0));
        NodeBase *sink = addDelay(&scene, QPointF(440, 0));
        NodeBase *entry = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(0, 220));
        NodeBase *consumer = addFormula(&scene, QStringLiteral("1"), QPointF(220, 140));
        NodeBase *producer = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(220, 320));
        NodeBase *merge = addNodeById(&scene, QStringLiteral("TwoInputMergeProbeNode"),
                                      QPointF(480, 220));
        QVERIFY(gen && caller && sink && entry && consumer && producer && merge);
        connectNodes(&scene, gen, caller);
        connectNodes(&scene, caller, sink);

        // 入口分别驱动两个分支；消费者与生产者之间没有画布连线。
        QVERIFY(scene.createConnection(entry->outputPorts().first(),
                                       consumer->inputPorts().first(), true));
        QVERIFY(scene.createConnection(entry->outputPorts().first(),
                                       producer->inputPorts().first(), true));
        QVERIFY(scene.createConnection(consumer->outputPorts().first(),
                                       merge->inputPorts().first(), true));
        QVERIFY(scene.createConnection(producer->outputPorts().first(),
                                       merge->inputPorts()[1], true));
        consumer->setParam(QStringLiteral("expression"), QStringLiteral("1"));
        consumer->setParam(QStringLiteral("__sub__expression"),
                           QStringLiteral("{%1.value}").arg(producer->moduleId()));
        producer->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 2"));

        selectOnly(&scene, {entry, consumer, producer, merge});
        QString error;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("订阅排序"), &error),
                 qPrintable(error));

        // 固定一个对消费者不利的保存顺序：拓扑排序必须仅凭 __sub__ 把生产者提前。
        SubFlowDef definition = scene.subFlowByName(QStringLiteral("订阅排序"));
        QCOMPARE(definition.input, entry->moduleId());
        QCOMPARE(definition.output, merge->moduleId());
        definition.members = {entry->moduleId(), consumer->moduleId(),
                             producer->moduleId(), merge->moduleId()};
        QJsonObject extras = scene.extrasToJson();
        QJsonArray subFlows = extras.value(QStringLiteral("subFlows")).toArray();
        for (int i = 0; i < subFlows.size(); ++i) {
            QJsonObject item = subFlows.at(i).toObject();
            if (item.value(QStringLiteral("name")).toString() == definition.name) {
                item.insert(QStringLiteral("members"), definition.toJson().value(QStringLiteral("members")));
                subFlows.replace(i, item);
            }
        }
        extras.insert(QStringLiteral("subFlows"), subFlows);
        scene.extrasFromJson(extras);
        QCOMPARE(scene.subFlowByName(QStringLiteral("订阅排序")).members,
                 definition.members);

        const RoundResult result = runOneRound(&scene, planDriven);
        QVERIFY2(result.errors.isEmpty(),
                 qPrintable(QStringLiteral("planDriven=%1 errors=%2")
                                .arg(planDriven).arg(result.errors.join(QStringLiteral("|")))));
        QVERIFY2(result.lastByNode.value(producer->fullName(), false), "生产者未成功执行");
        QVERIFY2(result.lastByNode.value(consumer->fullName(), false),
                 "消费者未成功执行：子流程排序必须纳入 __sub__ 依赖");
        QCOMPARE(readOutNumber(producer), 12.0);
        QCOMPARE(readOutNumber(consumer), 12.0);

        // 局部“从此执行”：生产者的新参数必须连带重算 __sub__ 消费者，
        // 不能只沿画布出边把汇合节点纳入下游。
        auto executorToken = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *executor = executorToken->executor();
        QStringList localErrors;
        QObject::connect(executor, &FlowExecutor::executionError, executor,
                         [&localErrors](const QString &message) { localErrors << message; },
                         Qt::DirectConnection);
        executor->setFlowName(QStringLiteral("SubFlowSubscriptionLocal"));
        executor->setFlowMode(FlowMode::SoftwareTrigger);
        executor->setStatsLogIntervalMs(0);
        executor->setFlowScene(&scene);
        producer->setInputData(0, entry->getOutputData(0));
        producer->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 3"));
        executor->executeFrom(producer);
        QVERIFY2(localErrors.isEmpty(), qPrintable(localErrors.join(QStringLiteral("\n"))));
        QCOMPARE(readOutNumber(producer), 18.0);
        QCOMPARE(readOutNumber(consumer), 18.0);
        QCOMPARE(consumer->getParam(QStringLiteral("__sub__expression")).toString(),
                 QStringLiteral("{%1.value}").arg(producer->moduleId()));
        executor->setFlowScene(nullptr);
    }
}

void SubFlowTest::testSubFlowMemberOrderUsesLogicalInputBindings()
{
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *gen = addFormula(&scene, QStringLiteral("5"), QPointF(0, 0));
        NodeBase *caller = addCaller(&scene, QStringLiteral("逻辑槽排序"), QPointF(220, 0));
        NodeBase *sink = addDelay(&scene, QPointF(440, 0));
        NodeBase *entry = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(0, 220));
        NodeBase *consumer = addFormula(&scene, QStringLiteral("p0 + p1"), QPointF(220, 140));
        NodeBase *producer = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(220, 320));
        NodeBase *merge = addNodeById(&scene, QStringLiteral("TwoInputMergeProbeNode"),
                                      QPointF(480, 220));
        QVERIFY(gen && caller && sink && entry && consumer && producer && merge);
        connectNodes(&scene, gen, caller);
        connectNodes(&scene, caller, sink);
        QVERIFY(scene.createConnection(entry->outputPorts().first(),
                                       consumer->inputPorts().first(), true));
        QVERIFY(scene.createConnection(entry->outputPorts().first(),
                                       producer->inputPorts().first(), true));
        QVERIFY(scene.createConnection(consumer->outputPorts().first(),
                                       merge->inputPorts().first(), true));
        QVERIFY(scene.createConnection(producer->outputPorts().first(),
                                       merge->inputPorts()[1], true));

        const int p1Slot = 1;   // FormulaNode：0 为真实 p0 端口，1 为逻辑 p1 槽。
        QCOMPARE(consumer->logicalInputPortCount(), 4);
        consumer->setInputBinding(p1Slot, producer->moduleId(), 0);

        selectOnly(&scene, {entry, consumer, producer, merge});
        QString error;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("逻辑槽排序"), &error),
                 qPrintable(error));
        QVERIFY(overrideSubFlowMemberOrder(&scene, QStringLiteral("逻辑槽排序"),
                                           {entry->moduleId(), consumer->moduleId(),
                                            producer->moduleId(), merge->moduleId()}));

        const RoundResult result = runOneRound(&scene, planDriven);
        QVERIFY2(result.errors.isEmpty(),
                 qPrintable(QStringLiteral("planDriven=%1 errors=%2")
                                .arg(planDriven).arg(result.errors.join(QStringLiteral("|")))));
        QCOMPARE(readOutNumber(entry), 6.0);
        QCOMPARE(readOutNumber(producer), 12.0);
        QCOMPARE(readOutNumber(consumer), 18.0);
        QCOMPARE(consumer->inputBindings().value(p1Slot).sourceModuleId,
                 producer->moduleId());
    }
}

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

void SubFlowTest::testSubFlowCallInsideConditionalBranchWithinLoop()
{
    // 组合：外层 Loop(2) → 主图 ConditionNode → TRUE/FALSE 各一个调用点，两个调用点
    // 共享同一子流程定义；成员 m1 通过文本引用读取外层 Loop.iteration，m2 消费 m1。
    // 这条与 testLoopDrivenReferencesInsideConditionalSubFlow 互补：那条的条件在子流程
    // 内部，这里分支决定的是调用点本身是否激活。
    // 每轮恰好一个调用点激活：调用点每迭代 1 次、成员每迭代恰 1 次（不得因两个调用点
    // 重复调度），未激活调用点被跳过且输出不得沿用上一轮。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *loop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *condition = addNodeById(&scene, QStringLiteral("ConditionNode"),
                                          QPointF(220, 0));
        NodeBase *trueCaller = addCaller(&scene, QStringLiteral("分支迭代"), QPointF(440, 0));
        NodeBase *falseCaller = addCaller(&scene, QStringLiteral("分支迭代"), QPointF(440, 220));
        NodeBase *m1 = addFormula(&scene, QStringLiteral("0"), QPointF(0, 220));
        NodeBase *m2 = addFormula(&scene, QStringLiteral("p0 + 100"), QPointF(220, 220));
        QVERIFY(loop && condition && trueCaller && falseCaller && m1 && m2);
        loop->setParam(QStringLiteral("loopCount"), 2);
        loop->setInputData(0, makeTestImage());
        condition->setParam(QStringLiteral("condition"), true);
        m1->setParam(QStringLiteral("expression"),
                     QStringLiteral("{%1.iteration}").arg(loop->moduleId()));
        QVERIFY(scene.createConnection(loop->outputPorts().first(),
                                       condition->inputPorts().first(), true));
        QVERIFY(scene.createConnection(condition->outputPorts().value(1),
                                       trueCaller->inputPorts().first(), true));
        QVERIFY(scene.createConnection(condition->outputPorts().value(2),
                                       falseCaller->inputPorts().first(), true));
        QVERIFY(scene.createConnection(m1->outputPorts().first(),
                                       m2->inputPorts().first(), true));
        selectOnly(&scene, { m1, m2 });
        QString definitionError;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("分支迭代"), &definitionError),
                 qPrintable(definitionError));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("SubFlowInConditionalWithinLoop"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);
        QStringList errors;
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);
        QHash<NodeBase *, int> runs;
        QHash<NodeBase *, int> branchSkips;
        QList<double> entryValues;
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&](QPointer<NodeBase> node, bool ok, quint64) {
                             if (!ok || !node)
                                 return;
                             ++runs[node.data()];
                             if (node == m1)
                                 entryValues.append(readOutNumber(m1));
                         }, Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                         [&](QPointer<NodeBase> node, const QString &reason, quint64) {
                             if (node && reason == QStringLiteral("分支未激活"))
                                 ++branchSkips[node.data()];
                         }, Qt::DirectConnection);

        const auto runRound = [&] {
            exec->startExecution();
            QVERIFY2(exec->wait(15000), "分支内子流程未在时限内结束");
            QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
        };
        const auto resetCounters = [&] {
            runs.clear();
            branchSkips.clear();
            entryValues.clear();
            errors.clear();
        };

        runRound();
        QCOMPARE(runs.value(trueCaller), 2);   // 2 次迭代 ⇒ 激活调用点每迭代一次
        QCOMPARE(runs.value(falseCaller), 0);
        QCOMPARE(branchSkips.value(falseCaller), 2);
        QCOMPARE(runs.value(m1), 2);            // 成员每迭代恰一次，不因两个调用点翻倍
        QCOMPARE(runs.value(m2), 2);
        QCOMPARE(entryValues.size(), 2);
        QCOMPARE(entryValues.value(0), 1.0);
        QCOMPARE(entryValues.value(1), 2.0);
        QVERIFY2(qAbs(readOutNumber(m2) - 102.0) < 1e-9,
                 qPrintable(QStringLiteral("第二次迭代 m2=%1，期望 102（2+100）")
                                .arg(readOutNumber(m2), 0, 'f', 6)));

        // 第二轮切 FALSE：另一调用点接管，成员仍每迭代一次；旧调用点输出不得沿用。
        condition->setParam(QStringLiteral("condition"), false);
        resetCounters();
        runRound();
        QCOMPARE(runs.value(trueCaller), 0);
        QCOMPARE(branchSkips.value(trueCaller), 2);
        QCOMPARE(runs.value(falseCaller), 2);
        QCOMPARE(runs.value(m1), 2);
        QCOMPARE(runs.value(m2), 2);
        QCOMPARE(entryValues.size(), 2);
        QCOMPARE(entryValues.value(0), 1.0);
        QCOMPARE(entryValues.value(1), 2.0);
        QVERIFY2(!trueCaller->getOutputData(0), "未选支路的调用点不得保留上一轮输出");
        QVERIFY2(falseCaller->getOutputData(0), "接管支路的调用点应有本轮输出");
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

void SubFlowTest::testValidNestedSubFlowsExecuteAndRecompute()
{
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *source = addFormula(&scene, QStringLiteral("5"), QPointF(0, 0));
        NodeBase *outerCaller = addCaller(&scene, QStringLiteral("外层加工"), QPointF(220, 0));
        NodeBase *sink = addFormula(&scene, QStringLiteral("p0"), QPointF(440, 0));

        NodeBase *innerEntry = addFormula(&scene, QStringLiteral("p0 * 2"), QPointF(0, 220));
        NodeBase *innerExit = addFormula(&scene, QStringLiteral("p0 + 1"), QPointF(220, 220));
        NodeBase *innerCaller = addCaller(&scene, QStringLiteral("内层翻倍"), QPointF(220, 440));
        NodeBase *outerExit = addFormula(&scene, QStringLiteral("p0 * 3"), QPointF(440, 440));

        QVERIFY(source && outerCaller && sink && innerEntry && innerExit
                && innerCaller && outerExit);
        connectNodes(&scene, source, outerCaller);
        connectNodes(&scene, outerCaller, sink);
        connectNodes(&scene, innerEntry, innerExit);
        connectNodes(&scene, innerCaller, outerExit);

        selectOnly(&scene, {innerEntry, innerExit});
        QString definitionError;
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("内层翻倍"), &definitionError),
                 qPrintable(definitionError));
        selectOnly(&scene, {innerCaller, outerExit});
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("外层加工"), &definitionError),
                 qPrintable(definitionError));

        const RoundResult first = runOneRound(&scene, planDriven);
        QVERIFY2(first.errors.isEmpty(),
                 qPrintable(QStringLiteral("plan=%1 errors=%2")
                                .arg(planDriven).arg(first.errors.join(';'))));
        QCOMPARE(readOutNumber(innerEntry), 10.0);
        QCOMPARE(readOutNumber(innerExit), 11.0);
        QCOMPARE(readOutNumber(outerExit), 33.0);
        QCOMPARE(readOutNumber(sink), 33.0);
        QCOMPARE(first.runCounts.value(source->fullName()), 1);
        QCOMPARE(first.runCounts.value(outerCaller->fullName()), 1);
        QCOMPARE(first.runCounts.value(innerCaller->fullName()), 1);
        QCOMPARE(first.runCounts.value(innerEntry->fullName()), 1);
        QCOMPARE(first.runCounts.value(innerExit->fullName()), 1);
        QCOMPARE(first.runCounts.value(outerExit->fullName()), 1);
        QCOMPARE(first.runCounts.value(sink->fullName()), 1);
        QCOMPARE(first.subflowSchedulingSkips.value(innerEntry->fullName()), 0);
        QCOMPARE(first.subflowSchedulingSkips.value(innerExit->fullName()), 0);
        QCOMPARE(first.subflowSchedulingSkips.value(innerCaller->fullName()), 0);
        QCOMPARE(first.subflowSchedulingSkips.value(outerExit->fullName()), 0);

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("NestedSubFlowLocal"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);
        QStringList errors;
        QHash<NodeBase *, int> runs;
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&runs](QPointer<NodeBase> node, bool ok, quint64) {
                             if (ok && node)
                                 ++runs[node.data()];
                         }, Qt::DirectConnection);

        innerEntry->setParam(QStringLiteral("expression"), QStringLiteral("p0 * 3"));
        outerCaller->setInputData(0, source->getOutputData(0));
        exec->executeUpTo(outerCaller);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
        QCOMPARE(readOutNumber(innerEntry), 15.0);
        QCOMPARE(readOutNumber(innerExit), 16.0);
        QCOMPARE(readOutNumber(outerExit), 48.0);
        QCOMPARE(runs.value(outerCaller), 1);
        QCOMPARE(runs.value(innerCaller), 1);
        QCOMPARE(runs.value(innerEntry), 1);
        QCOMPARE(runs.value(innerExit), 1);
        QCOMPARE(runs.value(outerExit), 1);
        QCOMPARE(runs.value(sink), 0);
        QCOMPARE(runs.value(source), 1);   // executeUpTo 会带上游；下游 sink 不执行

        exec->setFlowScene(nullptr);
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

void SubFlowTest::testRecursionRejectedInLocalExecution()
{
    // OP-032 边界：局部执行（executeFrom/executeUpTo）中的子流程递归也必须显式失败、不得挂起。
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *callerA = addCaller(&scene, QStringLiteral("A"), QPointF(220, 0));
    NodeBase *innerAB = addCaller(&scene, QStringLiteral("B"), QPointF(0, 220));
    NodeBase *mA = addDelay(&scene, QPointF(220, 220));
    NodeBase *innerBA = addCaller(&scene, QStringLiteral("A"), QPointF(0, 440));
    NodeBase *mB = addDelay(&scene, QPointF(220, 440));
    QVERIFY(gen && callerA && innerAB && mA && innerBA && mB);
    connectNodes(&scene, gen, callerA);
    QVERIFY(scene.createConnection(innerAB->outputPorts().first(), mA->inputPorts().first(), true));
    QVERIFY(scene.createConnection(innerBA->outputPorts().first(), mB->inputPorts().first(), true));
    QString err;
    selectOnly(&scene, { innerAB, mA });
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("A"), &err), qPrintable(err));
    selectOnly(&scene, { innerBA, mB });
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("B"), &err), qPrintable(err));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    QStringList errors;
    QObject::connect(exec, &FlowExecutor::executionError, exec,
                     [&errors](const QString &message) { errors << message; },
                     Qt::DirectConnection);
    exec->setFlowName(QStringLiteral("SubFlowRecursionLocal"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setFlowScene(&scene);
    exec->executeUpTo(callerA);   // 必须返回而不是递归到底/挂起
    exec->setFlowScene(nullptr);
    QCoreApplication::processEvents();

    bool hasRecursionError = false;
    for (const QString &e : errors)
        if (e.contains(QStringLiteral("递归")))
            hasRecursionError = true;
    QVERIFY2(hasRecursionError, qPrintable(errors.join(QStringLiteral("\n"))));
}

void SubFlowTest::testDeepNestingRejected()
{
    // OP-032 边界：非重复调用的超深嵌套必须命中深度上限并显式报错（不是栈溢出）。
    // S1→S2→…→S9：进入 S9 时调用栈已有 8 层，应被 kMaxSubFlowDepth 拒绝。
    FlowScene scene;
    NodeBase *gen = addFormula(&scene, QStringLiteral("1"), QPointF(0, 0));
    NodeBase *root = addCaller(&scene, QStringLiteral("S1"), QPointF(220, 0));
    QVERIFY(gen && root);
    connectNodes(&scene, gen, root);

    QList<NodeBase *> members;
    QList<NodeBase *> callers;
    for (int i = 1; i <= 9; ++i)
        members << addDelay(&scene, QPointF(0, 220 + i * 60));
    for (int i = 1; i <= 8; ++i)
        callers << addCaller(&scene, QStringLiteral("S%1").arg(i + 1), QPointF(220, 220 + i * 60));
    for (NodeBase *n : members) QVERIFY(n);
    for (NodeBase *n : callers) QVERIFY(n);

    QString err;
    for (int i = 1; i <= 8; ++i) {
        // 调用点 → 成员：定义时据此确定唯一入口/出口。
        QVERIFY(scene.createConnection(callers.at(i - 1)->outputPorts().first(),
                                       members.at(i - 1)->inputPorts().first(), true));
        selectOnly(&scene, { callers.at(i - 1), members.at(i - 1) });
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("S%1").arg(i), &err), qPrintable(err));
    }
    // 链尾 S9：两个成员，不再调用，仅作为深度上限的进入点。
    NodeBase *tail = addDelay(&scene, QPointF(220, 800));
    QVERIFY(tail);
    QVERIFY(scene.createConnection(members.at(8)->outputPorts().first(),
                                   tail->inputPorts().first(), true));
    selectOnly(&scene, { members.at(8), tail });
    QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("S9"), &err), qPrintable(err));

    const RoundResult r = runOneRound(&scene);
    bool hasDepthError = false;
    for (const QString &e : r.errors)
        if (e.contains(QStringLiteral("深度")))
            hasDepthError = true;
    QVERIFY2(hasDepthError, qPrintable(r.errors.join(QStringLiteral("\n"))));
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

void SubFlowTest::testNestedLoopSubFlowReadsEnclosingLoopIterations()
{
    // OP-032 未覆盖组合：外层 Loop -> 子流程 A -> 内层 Loop -> 子流程 B -> 成员公式，
    // 成员同时读取外层 Loop.iteration 与内层 Loop.iteration；验证四层嵌套的调度次数、
    // 跨层文本引用与第二/三轮内层 loopCount 变化后的独立真值。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        NodeBase *outerLoop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(0, 0));
        NodeBase *outerCaller = addCaller(&scene, QStringLiteral("外层嵌套"), QPointF(240, 0));
        NodeBase *sink = addDelay(&scene, QPointF(480, 0));
        QVERIFY(outerLoop && outerCaller && sink);
        outerLoop->setParam(QStringLiteral("loopCount"), 2);
        outerLoop->setInputData(0, makeTestImage());
        connectNodes(&scene, outerLoop, outerCaller);
        connectNodes(&scene, outerCaller, sink);

        // 最内层子流程 B：单成员公式，同时引用外层与内层循环 iteration。
        NodeBase *innerFormula = addFormula(
            &scene, QStringLiteral("0"), QPointF(0, 520));
        NodeBase *innerSink = addFormula(
            &scene, QStringLiteral("p0 + 100"), QPointF(220, 520));
        QVERIFY(innerFormula && innerSink);
        connectNodes(&scene, innerFormula, innerSink);
        QString definitionError;

        // A 的成员：入口公式（读外层 iteration）、内层 Loop(2)、调用 B 的调用点。
        NodeBase *entry = addFormula(&scene, QStringLiteral("0"), QPointF(0, 240));
        NodeBase *innerLoop = addNodeById(&scene, QStringLiteral("LoopNode"), QPointF(180, 240));
        NodeBase *innerCaller = addCaller(&scene, QStringLiteral("最内层"), QPointF(360, 240));
        QVERIFY(entry && innerLoop && innerCaller);
        innerLoop->setParam(QStringLiteral("loopCount"), 2);
        entry->setParam(QStringLiteral("expression"),
                        QStringLiteral("{%1.iteration}").arg(outerLoop->moduleId()));
        innerFormula->setParam(
            QStringLiteral("expression"),
            QStringLiteral("{%1.iteration} * 10 + {%2.iteration}")
                .arg(outerLoop->moduleId())
                .arg(innerLoop->moduleId()));
        connectNodes(&scene, entry, innerLoop);
        connectNodes(&scene, innerLoop, innerCaller);

        selectOnly(&scene, { innerFormula, innerSink });
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("最内层"), &definitionError),
                 qPrintable(definitionError));
        selectOnly(&scene, { entry, innerLoop, innerCaller });
        QVERIFY2(scene.defineSubFlowFromSelection(QStringLiteral("外层嵌套"), &definitionError),
                 qPrintable(definitionError));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("NestedLoopSubFlowIterations"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        exec->setFlowScene(&scene);

        QStringList errors;
        QHash<NodeBase *, int> runs;
        QHash<NodeBase *, int> skipsAfterRun;
        QList<double> innerValues;
        QObject::connect(exec, &FlowExecutor::executionError, exec,
                         [&errors](const QString &message) { errors << message; },
                         Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeExecuted, exec,
                         [&](QPointer<NodeBase> node, bool ok, quint64) {
                             if (!ok || !node)
                                 return;
                             ++runs[node.data()];
                             if (node == innerSink)
                                 innerValues.append(readOutNumber(innerSink));
                         }, Qt::DirectConnection);
        QObject::connect(exec, &FlowExecutor::nodeSkipped, exec,
                         [&](QPointer<NodeBase> node, const QString &, quint64) {
                             if (node && runs.value(node.data()) > 0)
                                 ++skipsAfterRun[node.data()];
                         }, Qt::DirectConnection);

        const auto runRound = [&] {
            exec->startExecution();
            QVERIFY2(exec->wait(15000), "四层嵌套子流程未在时限内结束");
            QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral("\n"))));
        };

        runRound();
        QCOMPARE(runs.value(outerCaller), 2);
        QCOMPARE(runs.value(entry), 2);
        QCOMPARE(runs.value(innerCaller), 4);
        QCOMPARE(runs.value(innerFormula), 4);
        QCOMPARE(runs.value(innerSink), 4);
        QCOMPARE(runs.value(sink), 2);
        QCOMPARE(innerValues, (QList<double>{111.0, 112.0, 121.0, 122.0}));
        QCOMPARE(skipsAfterRun.value(innerCaller), 0);
        QCOMPARE(skipsAfterRun.value(innerFormula), 0);
        QCOMPARE(skipsAfterRun.value(innerSink), 0);
        QCOMPARE(skipsAfterRun.value(entry), 0);

        // 第二轮把内层循环次数改为 3：2 外层 × 3 内层，值必须按当前配置独立复算。
        innerLoop->setParam(QStringLiteral("loopCount"), 3);
        runs.clear();
        skipsAfterRun.clear();
        innerValues.clear();
        errors.clear();
        runRound();
        QCOMPARE(runs.value(outerCaller), 2);
        QCOMPARE(runs.value(entry), 2);
        QCOMPARE(runs.value(innerCaller), 6);
        QCOMPARE(runs.value(innerFormula), 6);
        QCOMPARE(runs.value(innerSink), 6);
        QCOMPARE(runs.value(sink), 2);
        QCOMPARE(innerValues, (QList<double>{111.0, 112.0, 113.0, 121.0, 122.0, 123.0}));
        QCOMPARE(skipsAfterRun.value(innerFormula), 0);
        QCOMPARE(skipsAfterRun.value(innerSink), 0);

        exec->setFlowScene(nullptr);
    }
}

QTEST_MAIN(SubFlowTest)
#include "subflow_test.moc"
