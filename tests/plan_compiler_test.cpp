// OP-020：纯计划编译测试。只用 QtCore/QtTest + vfp_domain，不链接 vfp_core/GUI。
#include <QtTest>
#include <QFile>
#include "ExecutionPlan.h"

using namespace vfp::domain;

class PlanCompilerTest : public QObject
{
    Q_OBJECT
private slots:
    void w1ProjectToPlan();
    void topologicalOrder();
    void illegalGraphRejected();
    void missingTypeIdRejected();
    void paramRefPreserved();
    void logicalSubscriptionIsPartOfPlan();
    void textParameterReferenceIsOrderDependency();
    void planVersionFrozen();
    // OP-032：工程加载/计划编译共用的"引用缺失"单一事实源
    void missingReferencesArePreDiagnosed();
};

namespace {
GraphDocument w1Document()
{
    const QString path = QFINDTESTDATA("fixtures/w1/project.vfp");
    QFile file(path);
    return fromLegacySceneJson(
        QJsonDocument::fromJson(file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray())
            .object().value(QStringLiteral("scenes")).toArray().at(0).toObject());
}

ValidateConfig w1Config()
{
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) {
        return id == QStringLiteral("MvsImageSourceNode")
            || id == QStringLiteral("OpencvThresholdNode")
            || id == QStringLiteral("OpencvBlobNode")
            || id == QStringLiteral("ClassifyNode");
    };
    return cfg;
}

bool hasCode(const ExecutionPlan &plan, IssueCode code)
{
    for (const auto &issue : plan.diagnostics)
        if (issue.code == code) return true;
    return false;
}
}

void PlanCompilerTest::w1ProjectToPlan()
{
    const GraphDocument doc = w1Document();
    QCOMPARE(doc.nodes.size(), 4);
    QString error;
    const ExecutionPlan plan = compilePlan(doc, w1Config(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(validatePlan(plan, &error));
    QCOMPARE(plan.nodes.size(), 4);
    QCOMPARE(plan.bindings.size(), 3);
    const int ids[] = {1, 2, 3, 4};
    const char *types[] = {"MvsImageSourceNode", "OpencvThresholdNode",
                           "OpencvBlobNode", "ClassifyNode"};
    for (int i = 0; i < 4; ++i) {
        QCOMPARE(plan.nodes[i].moduleId, ids[i]);
        QCOMPARE(plan.nodes[i].typeId, QString::fromLatin1(types[i]));
    }
    QCOMPARE(plan.nodes[0].params.value(QStringLiteral("sourceType")).toInt(), 0);
    QCOMPARE(plan.nodes[1].params.value(QStringLiteral("lowThreshold")).toInt(), 128);
    QCOMPARE(plan.nodes[2].params.value(QStringLiteral("maxArea")).toInt(), 192);
    QCOMPARE(plan.nodes[3].params.value(QStringLiteral("thresholdHigh")).toInt(), 14);
}

void PlanCompilerTest::topologicalOrder()
{
    const ExecutionPlan plan = compilePlan(w1Document(), w1Config());
    QVERIFY(validatePlan(plan));
    // 计划内节点顺序即拓扑顺序：先图像源，再阈值，再 Blob/分类
    QCOMPARE(plan.nodes[0].moduleId, 1);
    QCOMPARE(plan.nodes[1].moduleId, 2);
    QVERIFY(planNodeIndex(plan, plan.nodes[0].uid) < planNodeIndex(plan, plan.nodes[1].uid));
    QVERIFY(planNodeIndex(plan, plan.nodes[1].uid) < planNodeIndex(plan, plan.nodes[2].uid));
    QVERIFY(planNodeIndex(plan, plan.nodes[0].uid) < planNodeIndex(plan, plan.nodes[3].uid));
    QCOMPARE(toJson(plan).value(QStringLiteral("bindings")).toArray().size(), 3);
}

void PlanCompilerTest::illegalGraphRejected()
{
    GraphDocument doc = w1Document();
    const NodeUid first = doc.nodes.first().uid;
    const NodeUid last = doc.nodes.last().uid;
    GraphEdge back;
    back.uid = makeEdgeUid();
    back.from = last;
    back.to = first;
    doc.edges.append(back);   // 4 -> 1 形成环
    QString error;
    const ExecutionPlan cyclic = compilePlan(doc, w1Config(), &error);
    QVERIFY(!error.isEmpty());
    QVERIFY(hasCode(cyclic, IssueCode::InvalidCycle));
    QVERIFY(!validatePlan(cyclic));

    GraphDocument dangling = w1Document();
    dangling.edges[0].to = makeNodeUid();
    const ExecutionPlan broken = compilePlan(dangling, w1Config(), &error);
    QVERIFY(hasCode(broken, IssueCode::DanglingEdge));
    QVERIFY(!validatePlan(broken));
}

void PlanCompilerTest::missingTypeIdRejected()
{
    GraphDocument doc = w1Document();
    doc.nodes[1].typeId.clear();
    QString error;
    const ExecutionPlan plan = compilePlan(doc, w1Config(), &error);
    QVERIFY(hasCode(plan, IssueCode::MissingTypeId));
    QVERIFY(!error.isEmpty());
    QVERIFY(!validatePlan(plan));

    GraphDocument unknown = w1Document();
    unknown.nodes[1].typeId = QStringLiteral("NoSuchOperator");
    const ExecutionPlan bad = compilePlan(unknown, w1Config(), &error);
    QVERIFY(hasCode(bad, IssueCode::UnknownTypeId));
}

void PlanCompilerTest::paramRefPreserved()
{
    GraphDocument doc = w1Document();
    doc.nodes[3].params[QStringLiteral("expr")] = QStringLiteral("{3.maxBlobArea}");
    const ExecutionPlan plan = compilePlan(doc, w1Config());
    QVERIFY(validatePlan(plan));
    QCOMPARE(plan.nodes[3].params.value(QStringLiteral("expr")).toString(),
             QStringLiteral("{3.maxBlobArea}"));
    QCOMPARE(normalizeRefText(QStringLiteral("{3.maxBlobArea}"), doc),
             QStringLiteral("{3.maxBlobArea}"));
}

void PlanCompilerTest::logicalSubscriptionIsPartOfPlan()
{
    GraphDocument doc = w1Document();
    // 分类节点（moduleId=4）的逻辑槽 1 订阅 Blob（moduleId=3）的 0 号输出。
    // 这是测试计划形状：真实注册表里 Classify 只有端口 0，因此不启用端口计数回调。
    QJsonObject binding{{QStringLiteral("slot"), 1},
                        {QStringLiteral("sourceModuleId"), 3},
                        {QStringLiteral("sourcePort"), 0}};
    node(doc, doc.nodes[3].uid)->inputBindings = QJsonArray{binding};
    const ExecutionPlan plan = compilePlan(doc, w1Config());
    QVERIFY2(validatePlan(plan), qPrintable(plan.diagnostics.isEmpty()
                                                ? QString()
                                                : plan.diagnostics.first().message));
    bool found = false;
    for (const auto &b : plan.bindings) {
        if (b.to == doc.nodes[3].uid && b.logicalSlot) {
            found = true;
            QCOMPARE(b.from, doc.nodes[2].uid);
            QCOMPARE(b.toPort, 1);
        }
    }
    QVERIFY(found);
    QCOMPARE(plan.nodes[3].inputBindings.size(), 1);

    // 反向订阅形成环：3 依赖 4，同时 4 又订阅 3，必须拒绝。
    QJsonObject reverse{{QStringLiteral("slot"), 1},
                        {QStringLiteral("sourceModuleId"), 4},
                        {QStringLiteral("sourcePort"), 0}};
    node(doc, doc.nodes[2].uid)->inputBindings = QJsonArray{reverse};
    const ExecutionPlan cyclic = compilePlan(doc, w1Config());
    QVERIFY(!validatePlan(cyclic));
    QVERIFY(hasCode(cyclic, IssueCode::InvalidCycle));
}

void PlanCompilerTest::textParameterReferenceIsOrderDependency()
{
    GraphDocument doc;
    const NodeUid consumer = addNode(doc, QStringLiteral("FormulaNode"), 101,
                                     QStringLiteral("consumer"));
    const NodeUid source = addNode(doc, QStringLiteral("FormulaNode"), 102,
                                   QStringLiteral("source"));
    node(doc, consumer)->params.insert(QStringLiteral("expression"),
                                       QStringLiteral("{102.value} + 1"));
    ValidateConfig config;
    config.isKnownTypeId = [](const QString &id) { return id == QStringLiteral("FormulaNode"); };

    QString error;
    ExecutionPlan plan = compilePlan(doc, config, &error);
    QVERIFY2(validatePlan(plan, &error), qPrintable(error));
    QCOMPARE(plan.nodes.size(), 2);
    QCOMPARE(plan.nodes.at(0).uid, source);
    QCOMPARE(plan.nodes.at(1).uid, consumer);
    // 文本引用只影响排序，不伪装成画布/订阅端口绑定。
    QVERIFY(plan.bindings.isEmpty());

    // 反向文本引用形成环时，validate 与 compilePlan 都必须拒绝。
    node(doc, source)->params.insert(QStringLiteral("expression"),
                                     QStringLiteral("{101.value} + 1"));
    plan = compilePlan(doc, config, &error);
    QVERIFY(hasCode(plan, IssueCode::InvalidCycle));
    QVERIFY(!validatePlan(plan));
}

void PlanCompilerTest::planVersionFrozen()
{
    const GraphDocument doc = w1Document();
    const ExecutionPlan first = compilePlan(doc, w1Config());
    QVERIFY(validatePlan(first));
    GraphDocument changed = doc;
    changed.nodes[1].params[QStringLiteral("lowThreshold")] = 200;
    const ExecutionPlan second = compilePlan(changed, w1Config());
    QVERIFY(validatePlan(second));
    QVERIFY(first.graphDigest != second.graphDigest);
    QCOMPARE(first.planVersion, 1);
    QCOMPARE(toJson(first).value(QStringLiteral("planVersion")).toInt(), 1);
    QCOMPARE(first.nodes[1].params.value(QStringLiteral("lowThreshold")).toInt(), 128);
}

void PlanCompilerTest::missingReferencesArePreDiagnosed()
{
    // 单一事实源：validate() 与 missingReferenceIssues() 必须给出一致的引用诊断。
    GraphDocument doc = w1Document();
    QVERIFY(doc.nodes.size() >= 2);
    const int selfModule = doc.nodes.at(0).moduleId;
    const GraphDocument before = doc;
    QVERIFY(missingReferenceIssues(before).isEmpty());

    // ① 引用不存在的模块（多造两处，验证"全部诊断"而非首条）
    doc.nodes[0].params[QStringLiteral("noteA")] = QStringLiteral("{987654.value}");
    doc.nodes[1].params[QStringLiteral("noteB")] = QStringLiteral("{987655}");
    const QVector<ValidationIssue> issues = missingReferenceIssues(doc);
    QCOMPARE(issues.size(), 2);
    for (const ValidationIssue &issue : issues)
        QCOMPARE(issue.code, IssueCode::InvalidBinding);
    // reason 字段排除仍生效（与 isNodeReasonKey 同口径）
    GraphDocument reasonDoc = before;
    reasonDoc.nodes[0].params[QStringLiteral("lastError")] = QStringLiteral("{987656}");
    QVERIFY(missingReferenceIssues(reasonDoc).isEmpty());

    // ② 自引用
    GraphDocument selfDoc = before;
    selfDoc.nodes[0].params[QStringLiteral("expression")] =
        QStringLiteral("{%1.value}").arg(selfModule);
    const QVector<ValidationIssue> selfIssues = missingReferenceIssues(selfDoc);
    QCOMPARE(selfIssues.size(), 1);
    QCOMPARE(selfIssues.first().code, IssueCode::InvalidCycle);

    // ③ compilePlan 的诊断里两条缺失都在（不再只留首条）
    const ExecutionPlan plan = compilePlan(doc, w1Config());
    QCOMPARE(plan.diagnostics.size(), 2);
    QVERIFY(hasCode(plan, IssueCode::InvalidBinding));
    QVERIFY(!validatePlan(plan));

    // 不同节点引用同一缺失模块：issue 的 subject 不同，展示文本不能按 message 合并。
    GraphDocument sameMissing = before;
    sameMissing.nodes[0].params[QStringLiteral("noteA")] = QStringLiteral("{987654.value}");
    sameMissing.nodes[1].params[QStringLiteral("noteB")] = QStringLiteral("{987654}");
    const QVector<ValidationIssue> sameIssues = missingReferenceIssues(sameMissing);
    QCOMPARE(sameIssues.size(), 2);
    const QStringList displayed = formatValidationIssues(sameMissing, sameIssues);
    QCOMPARE(displayed.size(), 2);
    QVERIFY(displayed.at(0) != displayed.at(1));

    // 逻辑订阅结构问题：不存在的源模块与同槽重复绑定都应进入共享预诊断。
    GraphDocument badSubscription = before;
    QJsonObject binding;
    binding.insert(QStringLiteral("slot"), 0);
    binding.insert(QStringLiteral("sourceModuleId"), 987654);
    binding.insert(QStringLiteral("sourcePort"), 0);
    badSubscription.nodes[0].inputBindings.append(binding);
    const QVector<ValidationIssue> subscriptionIssues = invalidSubscriptionIssues(badSubscription);
    QCOMPARE(subscriptionIssues.size(), 1);
    QCOMPARE(subscriptionIssues.first().subject, badSubscription.nodes[0].uid);
    QVERIFY(!validate(badSubscription, ValidateConfig()).isEmpty());
}

QTEST_GUILESS_MAIN(PlanCompilerTest)
#include "plan_compiler_test.moc"
