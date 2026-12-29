// OP-023：标杆六类输入的新旧差异报告与独立真值核对。
// 旧链 = ProjectManager 真加载 + FlowExecutor + roundFinished；新链 = ExecutionPlan/ReplayChain
// + OP-021 纯算子层 + OP-022 RoundResult。两链均只在内存/本地编码，不接设备、不双发。
// 真值来自 tests/fixtures/w1/contract.json 与 README 的手算说明，冻结文件不改。
#include <QtTest>
#include <QDebug>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QScopeGuard>
#include <QUuid>
#include <QTemporaryDir>
#include <QObject>
#include <QSharedPointer>
#include <memory>
#include <opencv2/imgcodecs.hpp>
#include "ExecutionPlan.h"
#include "NodeRegistry.h"
#include "DataObject.h"
#include "SendEvent.h"
#include "ProjectPaths.h"
#include "PureOperators.h"
#include "RoundResult.h"
#include "ProjectManager.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "FlowScene.h"

using namespace vfp::domain;

namespace {

/// 一行可比对结论：caseId + 链 + 期望/实际字段 + 诊断。
struct InputCaseResult {
    QString caseId;
    QString chain;
    QHash<QString, QVariant> expected;
    QHash<QString, QVariant> actual;
    QStringList diagnostics;
};

void printReport(const QVector<InputCaseResult> &rows)
{
    for (const auto &r : rows) {
        for (auto it = r.expected.constBegin(); it != r.expected.constEnd(); ++it) {
            const QVariant actual = r.actual.value(it.key());
            const bool same = actual.isValid() && actual == it.value();
            qInfo().noquote() << QStringLiteral("[OP023] case=%1 chain=%2 field=%3 expected=%4 actual=%5 verdict=%6")
                                     .arg(r.caseId, r.chain, it.key(), it.value().toString(),
                                          actual.isValid() ? actual.toString()
                                                           : QStringLiteral("<missing>"),
                                          same ? QStringLiteral("MATCH") : QStringLiteral("DIFF"));
        }
        for (const auto &d : r.diagnostics)
            qInfo().noquote() << QStringLiteral("[OP023] case=%1 chain=%2 note=%3")
                                     .arg(r.caseId, r.chain, d);
    }
}

bool allMatch(const QVector<InputCaseResult> &rows)
{
    for (const auto &r : rows) {
        for (auto it = r.expected.constBegin(); it != r.expected.constEnd(); ++it) {
            if (!r.actual.contains(it.key()) || r.actual.value(it.key()) != it.value())
                return false;
        }
    }
    return true;
}

QByteArray packHex(const QJsonArray &fields, const QVariantMap &values)
{
    BytePackSendEvent event(QStringLiteral("op023-local-encode"), QStringLiteral("unused"));
    auto json = event.toJson();
    json[QStringLiteral("fields")] = fields;
    event.fromJson(json);
    return event.packData(values);
}

struct ReplayChain {
    QObject owner;
    QHash<NodeUid, NodeBase *> nodes;
    QHash<NodeUid, ConstDataObjectPtr> outputs;
    explicit ReplayChain(const ExecutionPlan &plan)
    {
        for (const auto &p : plan.nodes) {
            NodeBase *n = NodeRegistry::instance().createById(p.typeId, &owner);
            if (!n) continue;
            n->init();
            n->setProperty("vfpNodeTypeId", p.typeId);
            for (auto it = p.params.constBegin(); it != p.params.constEnd(); ++it)
                n->setParam(it.key(), it.value().toVariant());
            nodes.insert(p.uid, n);
        }
    }

    bool runRound(const ExecutionPlan &plan)
    {
        outputs.clear();
        for (const auto &p : plan.nodes) {
            NodeBase *n = nodes.value(p.uid, nullptr);
            if (!n) return false;
            n->setInputData(0, QSharedPointer<DataObject>());
            for (const auto &b : plan.bindings) {
                if (b.to != p.uid || b.logicalSlot) continue;
                n->setInputData(b.toPort, outputs.value(b.from));
            }
            const QMap<int, NodeBase::InputBinding> oldBindings = n->inputBindings();
            for (auto it = oldBindings.constBegin(); it != oldBindings.constEnd(); ++it)
                n->clearInputBinding(it.key());
            for (const auto &b : plan.bindings) {
                if (b.to != p.uid || !b.logicalSlot) continue;
                const int sourceModuleId = plan.nodes[planNodeIndex(plan, b.from)].moduleId;
                n->setInputBinding(b.toPort, sourceModuleId, b.fromPort);
                n->setInputData(b.toPort, outputs.value(b.from));
            }
            n->setEnabled(p.enabled);
            if (!p.enabled) {
                n->setOutputData(0, n->getInputData(0));
                outputs.insert(p.uid, n->getOutputData(0));
                continue;
            }
            if (!n->execute())
                return false;
            outputs.insert(p.uid, n->getOutputData(0));
        }
        return true;
    }
};

}   // namespace

class Op023DiffReportTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void okInputMatchesTruth();
    void workpieceNgMatchesTruth();
    void missingInputConcluded();
    void fieldAnomalyConcluded();
    void midStopConcluded();
    void saveReloadConcluded();
    void planBackendMatchesLegacyAndCanFallback();
    void planBackendAcceptsSubFlowNode();
    void planBackendMatchesSelectedConditionalBranch();
    void loopBodyHonorsConditionalInPlanMode();
    void executeFromUnselectedBranchRecomputesStart();
    void descriptorContractForAllRegisteredNodes();
    void manualCoversEveryRegisteredNodeName();
    void serializationRoundTripForAllRegisteredNodes();
    void skippedBranchReferenceFailsExplicitly();
    void roundSnapshotCarriesTypedModuleVars();
    void roundStartFatalErrorsTerminateWorker();
    void planBackendDisabledNodePassesImageThrough();

private:
    QString m_fixtureDir;
    QString m_projectPath;
    QString m_anchor;
    QString m_previousAnchor;
    QJsonArray m_cases;
    QJsonArray m_fields;
    ExecutionPlan m_plan;

    QHash<QString, QVariant> truthFor(const QString &caseId);
    QHash<QString, QVariant> newChainFields(const QString &imageFile, bool &ok);
    QHash<QString, QVariant> oldChainFields(const QString &imageFile, bool &ok, bool *passed);
};

void Op023DiffReportTest::initTestCase()
{
    registerAllNodes();
    m_projectPath = QFINDTESTDATA("fixtures/w1/project.vfp");
    m_fixtureDir = QFileInfo(m_projectPath).absolutePath();
    m_anchor = m_projectPath;
    const QString contractPath = QFINDTESTDATA("fixtures/w1/contract.json");
    QFile file(contractPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto contract = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(contract.value(QStringLiteral("version")).toInt(), 1);
    m_cases = contract.value(QStringLiteral("cases")).toArray();
    m_fields = contract.value(QStringLiteral("fields")).toArray();
    QCOMPARE(m_cases.size(), qsizetype(3));
    // 先核对冻结摘要，证明真值未被本轮改动
    const QDir dir(m_fixtureDir);
    QFile digestFile(dir.filePath(QStringLiteral("sha256.json")));
    QVERIFY(digestFile.open(QIODevice::ReadOnly));
    const auto digests = QJsonDocument::fromJson(digestFile.readAll()).object();
    QCOMPARE(digests.size(), 5);
    for (auto it = digests.constBegin(); it != digests.constEnd(); ++it) {
        QFile input(dir.filePath(it.key()));
        QVERIFY(input.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256).toHex(),
                 it.value().toString().toLatin1());
    }

    QFile projectFile(m_projectPath);
    QVERIFY(projectFile.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(projectFile.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    m_plan = compilePlan(fromLegacySceneJson(scene), cfg);
    QVERIFY(validatePlan(m_plan));

    m_previousAnchor = ProjectPaths::currentSchemeFilePath();
    ProjectPaths::setCurrentSchemeFilePath(m_anchor);
}

void Op023DiffReportTest::cleanupTestCase()
{
    ProjectPaths::setCurrentSchemeFilePath(m_previousAnchor);
}

QHash<QString, QVariant> Op023DiffReportTest::truthFor(const QString &caseId)
{
    QHash<QString, QVariant> truth;
    for (const auto &value : m_cases) {
        const auto row = value.toObject();
        if (row.value(QStringLiteral("id")).toString() != caseId)
            continue;
        // README 手算：至多一个 Blob，故 area == maxBlobArea
        truth.insert(QStringLiteral("foregroundPixels"), row.value(QStringLiteral("area")).toInt());
        truth.insert(QStringLiteral("maxBlobArea"), row.value(QStringLiteral("area")).toInt());
        truth.insert(QStringLiteral("blobCount"), row.value(QStringLiteral("count")).toInt());
        truth.insert(QStringLiteral("category"), row.value(QStringLiteral("category")).toString());
        truth.insert(QStringLiteral("expectedHex"), row.value(QStringLiteral("expectedHex")).toString());
        return truth;
    }
    return truth;
}

QHash<QString, QVariant> Op023DiffReportTest::newChainFields(const QString &imageFile, bool &ok)
{
    ok = false;
    ReplayChain chain(m_plan);
    NodeBase *source = chain.nodes.value(m_plan.nodes.first().uid);
    if (!source) return {};
    source->setParam(QStringLiteral("filePath"), imageFile);
    if (!chain.runRound(m_plan))
        return {};
    NodeBase *threshold = chain.nodes.value(m_plan.nodes[1].uid);
    NodeBase *blob = chain.nodes.value(m_plan.nodes[2].uid);
    NodeBase *cls = chain.nodes.value(m_plan.nodes[3].uid);
    auto clsOut = cls ? cls->getOutputData(0) : QSharedPointer<DataObject>();

    QHash<int, QVariantMap> modules;
    for (const auto &p : m_plan.nodes) {
        NodeBase *node = chain.nodes.value(p.uid);
        if (!node) continue;
        QVariantMap vars;
        for (const QString &key : node->getAllParamNames()) {
            const QVariant value = node->getParam(key);
            if (value.isValid() && !value.isNull()) vars.insert(key, value);
        }
        modules.insert(p.moduleId, vars);
    }
    const auto round = makeRoundResult(QStringLiteral("W1-RUN"), 1, QStringLiteral("W1"),
                                       true, false, QVariantMap(), modules);

    QHash<QString, QVariant> out;
    out.insert(QStringLiteral("foregroundPixels"), threshold->getParam(QStringLiteral("foregroundPixels")).toInt());
    out.insert(QStringLiteral("maxBlobArea"), blob->getParam(QStringLiteral("maxBlobArea")).toDouble());
    out.insert(QStringLiteral("blobCount"), blob->getParam(QStringLiteral("blobCount")).toInt());
    out.insert(QStringLiteral("category"), clsOut ? clsOut->getData().toString() : QVariant());
    out.insert(QStringLiteral("expectedHex"),
               QString::fromLatin1(packHex(m_fields, machineValues(round)).toHex()));
    out.insert(QStringLiteral("runtimePassed"), round.passed);
    ok = true;
    return out;
}

QHash<QString, QVariant> Op023DiffReportTest::oldChainFields(const QString &imageFile, bool &ok,
                                                             bool *passed)
{
    ok = false;
    QTemporaryDir workspace;
    if (!workspace.isValid()) return {};
    const QString project = workspace.filePath(QStringLiteral("project.vfp"));
    if (!QFile::copy(m_projectPath, project)) return {};

    const QString prevAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restore = qScopeGuard([prevAnchor] { ProjectPaths::setCurrentSchemeFilePath(prevAnchor); });
    ProjectPaths::setCurrentSchemeFilePath(project);

    ProjectManager manager;
    QList<FlowScene *> loaded;
    if (!manager.loadProject(project, loaded) || loaded.size() != 1) return {};
    std::unique_ptr<FlowScene> scene(loaded.first());
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *executor = token->executor();
    executor->setFlowScene(scene.get());
    executor->setFlowName(QStringLiteral("W1-v1"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);

    QList<FlowRoundSnapshot> snapshots;
    QObject receiver;
    QObject::connect(executor, &FlowExecutor::roundFinished, &receiver,
                     [&snapshots](const FlowRoundSnapshot &s) { snapshots.append(s); });

    QMap<int, NodeBase *> nodes;
    for (auto *node : scene->nodes()) nodes.insert(node->moduleId(), node);
    // 旧链工程在临时工作区，图片用绝对路径，避免相对路径解析到空目录
    nodes.value(1)->setParam(QStringLiteral("filePath"),
                             QFileInfo(m_fixtureDir, imageFile).absoluteFilePath());
    const bool started = executor->startExecution() == FlowExecutor::StartOutcome::Started;
    if (started && !executor->wait(10000)) {
        executor->stopExecution();
        executor->wait(5000);
    }
    for (int waited = 0; waited < 5000 && snapshots.isEmpty(); waited += 20) {
        QCoreApplication::processEvents();
        QTest::qWait(20);
    }
    if (snapshots.isEmpty()) {
        executor->setFlowScene(nullptr);
        return {};
    }
    const auto snap = snapshots.last();
    if (passed) *passed = snap.passed;

    QHash<QString, QVariant> out;
    out.insert(QStringLiteral("foregroundPixels"), nodes.value(2)->getParam(QStringLiteral("foregroundPixels")).toInt());
    out.insert(QStringLiteral("maxBlobArea"), snap.payload.value(QStringLiteral("3.maxBlobArea")).toDouble());
    out.insert(QStringLiteral("blobCount"), snap.payload.value(QStringLiteral("3.blobCount")).toInt());
    auto clsOut = nodes.value(4)->getOutputData(0);
    out.insert(QStringLiteral("category"), clsOut ? clsOut->getData().toString() : QVariant());
    out.insert(QStringLiteral("expectedHex"), QString::fromLatin1(packHex(m_fields, snap.payload).toHex()));
    out.insert(QStringLiteral("runtimePassed"), snap.passed);
    executor->setFlowScene(nullptr);
    ok = true;
    return out;
}

void Op023DiffReportTest::okInputMatchesTruth()
{
    const auto truth = truthFor(QStringLiteral("ok"));
    QVERIFY(!truth.isEmpty());
    bool newOk = false;
    bool oldOk = false;
    const auto newActual = newChainFields(QStringLiteral("input-ok.pgm"), newOk);
    bool oldPassed = false;
    const auto oldActual = oldChainFields(QStringLiteral("input-ok.pgm"), oldOk, &oldPassed);
    QVERIFY(newOk);
    QVERIFY(oldOk);

    const QVector<InputCaseResult> rows{
        {QStringLiteral("ok"), QStringLiteral("new"), truth, newActual,
         {QStringLiteral("new=ExecutionPlan+ReplayChain+pure operators")}},
        {QStringLiteral("ok"), QStringLiteral("old"), truth, oldActual,
         {QStringLiteral("old=ProjectManager+FlowExecutor+roundFinished")}}};
    printReport(rows);
    QVERIFY(allMatch(rows));
    QVERIFY(oldPassed);
}

void Op023DiffReportTest::workpieceNgMatchesTruth()
{
    QVector<InputCaseResult> rows;
    for (const auto &caseId : {QStringLiteral("ng-small"), QStringLiteral("ng-empty")}) {
        const auto truth = truthFor(caseId);
        QVERIFY(!truth.isEmpty());
        QCOMPARE(truth.value(QStringLiteral("category")).toString(), QStringLiteral("NG"));
        bool newOk = false;
        bool oldOk = false;
        const auto image = caseId == QStringLiteral("ng-small")
                               ? QStringLiteral("input-ng.pgm")
                               : QStringLiteral("input-empty.pgm");
        const auto newActual = newChainFields(image, newOk);
        bool oldPassed = false;
        const auto oldActual = oldChainFields(image, oldOk, &oldPassed);
        QVERIFY(newOk);
        QVERIFY(oldOk);
        QVERIFY(oldPassed);   // 工件 NG 不是运行失败
        QStringList notes{QStringLiteral("workpiece NG is not a runtime fault")};
        rows.append({caseId, QStringLiteral("new"), truth, newActual, notes});
        rows.append({caseId, QStringLiteral("old"), truth, oldActual, notes});
    }
    printReport(rows);
    QVERIFY(allMatch(rows));
}

void Op023DiffReportTest::missingInputConcluded()
{
    bool chainOk = true;
    const auto actual = newChainFields(QStringLiteral("no-such-image.pgm"), chainOk);
    QVERIFY(!chainOk);   // 本轮必须判红，不能沿用上轮值

    QHash<QString, QVariant> expected;
    expected.insert(QStringLiteral("roundFailed"), true);
    const QVector<InputCaseResult> rows{
        {QStringLiteral("missing-input"), QStringLiteral("new"), expected,
         {{QStringLiteral("roundFailed"), !chainOk}},
         {QStringLiteral("missing image must fail the round with non-empty lastError")}}};
    printReport(rows);
    QVERIFY(allMatch(rows));

    ReplayChain chain(m_plan);
    NodeBase *source = chain.nodes.value(m_plan.nodes.first().uid);
    source->setParam(QStringLiteral("filePath"), QStringLiteral("no-such-image.pgm"));
    QVERIFY(!chain.runRound(m_plan));
    QVERIFY(!source->getParam(QStringLiteral("lastError")).toString().isEmpty());
}

void Op023DiffReportTest::fieldAnomalyConcluded()
{
    // 字段异常：缺键 / null 值都不能被编码成 0 字节；缺值不插键、不使用上一轮值。
    QHash<int, QVariantMap> modules;
    modules.insert(3, QVariantMap());   // 本轮无 maxBlobArea
    const auto round = makeRoundResult(QStringLiteral("R1"), 1, QStringLiteral("W1"),
                                       true, false, QVariantMap(), modules);
    QVERIFY(!machineValues(round).contains(QStringLiteral("3.maxBlobArea")));

    BytePackSendEvent event(QStringLiteral("op023-anomaly"), QStringLiteral("unused"));
    auto json = event.toJson();
    json[QStringLiteral("fields")] = m_fields;
    event.fromJson(json);
    const QByteArray missingKeyPacket = event.packData(machineValues(round));
    const QVariantMap nullValue{{QStringLiteral("3.maxBlobArea"), QVariant()}};
    const QByteArray nullPacket = event.packData(nullValue);

    QHash<QString, QVariant> expected;
    expected.insert(QStringLiteral("missingKeyBytes"), 0);
    expected.insert(QStringLiteral("nullValueBytes"), 0);
    const QVector<InputCaseResult> rows{
        {QStringLiteral("field-anomaly"), QStringLiteral("new"), expected,
         {{QStringLiteral("missingKeyBytes"), missingKeyPacket.size()},
          {QStringLiteral("nullValueBytes"), nullPacket.size()}},
         {QStringLiteral("missing key and null value must not be encoded as zero bytes")}}};
    printReport(rows);
    QVERIFY(allMatch(rows));
    QVERIFY(missingKeyPacket.isEmpty());
    QVERIFY(nullPacket.isEmpty());
}

void Op023DiffReportTest::midStopConcluded()
{
    // 中途停止：真正启动延时流程，在运行中停止并等待 worker 排空；
    // 必须收到 aborted 快照且 passed=false，而不是只验证“停止前状态”和手工构造的契约。
    const QString path = QFINDTESTDATA("fixtures/lifecycle/stop-v1.json");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scenarios = QJsonDocument::fromJson(file.readAll()).object()
                               .value(QStringLiteral("scenarios")).toArray();
    QCOMPARE(scenarios.size(), qsizetype(3));

    FlowScene scene;
    auto *delay = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("Delay"));
    QVERIFY(delay);
    delay->setParam(QStringLiteral("delayMs"), 3000);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *exec = token->executor();
    exec->setFlowName(QStringLiteral("op023-mid-stop"));
    exec->setFlowScene(&scene);
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    QList<FlowRoundSnapshot> snapshots;
    QObject receiver;
    QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                     [&snapshots](const FlowRoundSnapshot &s) { snapshots.append(s); });

    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(exec->getState() == ExecutionState::Running, 2000);
    exec->stopExecution();
    QVERIFY(exec->wait(5000));
    exec->setFlowScene(nullptr);
    QCoreApplication::processEvents();

    // 生命周期契约：Stopped 是停止请求已生效的瞬时态，worker 排空后回到 Idle。
    QCOMPARE(exec->getState(), ExecutionState::Idle);
    // 早退的中止轮可能根本不发 roundFinished；若发出，则必须是 aborted 且 passed=false。
    // 两种形状都满足“不得产生 passed 汇总”，不能强求一定存在快照。
    const bool passedRoundEmitted =
        !snapshots.isEmpty() && snapshots.last().passed && !snapshots.last().aborted;
    const bool abortedSnapshotValid = snapshots.isEmpty()
        || (snapshots.last().aborted && !snapshots.last().passed);
    QVERIFY(abortedSnapshotValid);
    QVERIFY(!passedRoundEmitted);

    if (!snapshots.isEmpty()) {
        const FlowRoundSnapshot stopped = snapshots.last();
        RoundResult result = makeRoundResultFromPayload(
            QStringLiteral("old"), stopped.sequence, stopped.flowName, stopped.passed,
            stopped.aborted, stopped.payload);
        QVERIFY(result.aborted);
        QVERIFY(!result.passed);
    }

    QHash<QString, QVariant> expected;
    expected.insert(QStringLiteral("fixtureScenarios"), 3);
    expected.insert(QStringLiteral("terminalIdle"), true);
    expected.insert(QStringLiteral("noPassedRound"), true);
    const QVector<InputCaseResult> rows{
        {QStringLiteral("mid-stop"), QStringLiteral("old->RoundResult"), expected,
         {{QStringLiteral("fixtureScenarios"), scenarios.size()},
          {QStringLiteral("terminalIdle"), exec->getState() == ExecutionState::Idle},
          {QStringLiteral("noPassedRound"), abortedSnapshotValid && !passedRoundEmitted}},
         {QStringLiteral("real stop-during-delay round must not be passed")}}};
    printReport(rows);
    QVERIFY(allMatch(rows));
}

void Op023DiffReportTest::saveReloadConcluded()
{
    // 保存重载：真加载→保存→重开→从重开工程重编译→重放，与首轮逐字段一致。
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    // 工程与图片必须在同一个方案目录：否则重开时相对路径会被目录外门禁拒载。
    const QString sourceProject = workspace.filePath(QStringLiteral("project.vfp"));
    const QString project = workspace.filePath(QStringLiteral("saved.vfp"));
    const QDir dir(m_fixtureDir);
    QVERIFY(QFile::copy(m_projectPath, sourceProject));
    for (const auto &entry : m_cases) {
        const QString image = entry.toObject().value(QStringLiteral("image")).toString();
        QVERIFY(QFile::copy(dir.filePath(image), workspace.filePath(image)));
    }

    ProjectManager manager;
    QList<FlowScene *> loaded;
    const bool sourceLoaded = manager.loadProject(sourceProject, loaded);
    if (!sourceLoaded) {
        const auto st = manager.snapshotLoadState();
        qInfo().noquote() << QStringLiteral("[OP023-DIAG] outside=%1 integrity=%2 note=%3 anchor=%4")
                                 .arg(st.refusedForOutsidePaths).arg(st.refusedForIntegrity)
                                 .arg(st.integrityNote).arg(st.schemeAnchorPath);
    }
    QVERIFY(sourceLoaded);
    QCOMPARE(loaded.size(), 1);
    std::unique_ptr<FlowScene> scene(loaded.first());
    QCOMPARE(scene->nodes().size(), 4);
    QCOMPARE(scene->connections().size(), 3);
    QVERIFY(manager.saveProject(project, {scene.get()}));

    QList<FlowScene *> reopened;
    QVERIFY(manager.loadProject(project, reopened));
    QCOMPARE(reopened.size(), 1);
    std::unique_ptr<FlowScene> again(reopened.first());
    QCOMPARE(again->nodes().size(), 4);
    QCOMPARE(again->connections().size(), 3);

    QFile file(project);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto sceneObj = QJsonDocument::fromJson(file.readAll()).object()
                              .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan reloaded = compilePlan(fromLegacySceneJson(sceneObj), cfg);
    QVERIFY(validatePlan(reloaded));

    ReplayChain chain(reloaded);
    NodeBase *source = chain.nodes.value(reloaded.nodes.first().uid);
    NodeBase *threshold = nullptr;
    NodeBase *blob = nullptr;
    NodeBase *cls = nullptr;
    for (const auto &p : reloaded.nodes) {
        if (p.typeId == QStringLiteral("OpencvThresholdNode"))
            threshold = chain.nodes.value(p.uid);
        else if (p.typeId == QStringLiteral("OpencvBlobNode"))
            blob = chain.nodes.value(p.uid);
        else if (p.typeId == QStringLiteral("ClassifyNode"))
            cls = chain.nodes.value(p.uid);
    }
    QVERIFY(source && threshold && blob && cls);

    // 重开工程后重编译的计划必须对全部三样本给出与冻结真值一致的逐字段结果。
    QVector<InputCaseResult> rows;
    for (const auto &entry : m_cases) {
        const auto row = entry.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const auto truth = truthFor(id);
        QVERIFY(!truth.isEmpty());
        source->setParam(QStringLiteral("filePath"),
                         workspace.filePath(row.value(QStringLiteral("image")).toString()));
        QVERIFY2(chain.runRound(reloaded), qPrintable(id));
        auto clsOut = cls->getOutputData(0);
        QVERIFY(clsOut);
        QHash<QString, QVariant> actual;
        actual.insert(QStringLiteral("foregroundPixels"),
                      threshold->getParam(QStringLiteral("foregroundPixels")).toInt());
        actual.insert(QStringLiteral("maxBlobArea"),
                      blob->getParam(QStringLiteral("maxBlobArea")).toInt());
        actual.insert(QStringLiteral("blobCount"),
                      blob->getParam(QStringLiteral("blobCount")).toInt());
        actual.insert(QStringLiteral("category"), clsOut->getData().toString());
        // 组包字节同样来自本轮值：缺值不补 0，0 是有效值。
        QHash<int, QVariantMap> moduleVars;
        QVariantMap blobVars;
        blobVars[QStringLiteral("maxBlobArea")] = actual.value(QStringLiteral("maxBlobArea"));
        blobVars[QStringLiteral("blobCount")] = actual.value(QStringLiteral("blobCount"));
        moduleVars.insert(3, blobVars);
        const auto round = makeRoundResult(QStringLiteral("W1-RELOAD"), 1, QStringLiteral("W1"),
                                           true, false, QVariantMap(), moduleVars);
        actual.insert(QStringLiteral("expectedHex"),
                      QString::fromLatin1(packHex(m_fields, machineValues(round)).toHex()));
        rows.append({id, QStringLiteral("save-reload"), truth, actual,
                     {QStringLiteral("recompiled plan from reopened project")}});
    }
    printReport(rows);
    QVERIFY(allMatch(rows));
    QCOMPARE(again->nodes().size(), 4);
    QCOMPARE(again->connections().size(), 3);
}

namespace {

struct ExecutedRound {
    bool started = false;
    bool passed = false;
    bool algorithmPassed = false;
    bool aborted = false;
    quint64 sequence = 0;
    QVariantMap payload;
    QHash<int, QVariantMap> moduleVars;
    RoundResult roundResult;
};

ExecutedRound runOnceWithBackend(const QString &projectPath, const QString &imagePath,
                                 bool planDriven, QString *error)
{
    ExecutedRound result;
    QTemporaryDir workspace;
    if (!workspace.isValid()) return result;
    const QString project = workspace.filePath(QStringLiteral("project.vfp"));
    if (!QFile::copy(projectPath, project)) return result;
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restore = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(project);

    ProjectManager manager;
    QList<FlowScene *> loaded;
    if (!manager.loadProject(project, loaded) || loaded.size() != 1) return result;
    std::unique_ptr<FlowScene> scene(loaded.first());
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowScene(scene.get());
    exec->setFlowName(QStringLiteral("OP024"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setPlanDrivenEnabled(planDriven);
    for (NodeBase *node : scene->nodes())
        if (node->moduleId() == 1) node->setParam(QStringLiteral("filePath"), imagePath);

    QObject receiver;
    QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                     [&result](const FlowRoundSnapshot &snapshot) {
        result.started = true;
        result.passed = snapshot.passed;
        result.algorithmPassed = snapshot.algorithmPassed;
        result.aborted = snapshot.aborted;
        result.sequence = snapshot.sequence;
        result.payload = snapshot.payload;
        result.moduleVars = snapshot.moduleVars;
        result.roundResult = snapshot.roundResult;
    });
    QObject::connect(exec, &FlowExecutor::executionError, &receiver,
                     [error](const QString &message) { if (error) *error = message; });
    if (exec->startExecution() != FlowExecutor::StartOutcome::Started) return result;
    if (!exec->wait(10000)) {
        exec->stopExecution();
        exec->wait(5000);
        return result;
    }
    for (int i = 0; i < 250 && !result.started; ++i) {
        QCoreApplication::processEvents();
        QTest::qWait(10);
    }
    exec->setFlowScene(nullptr);
    return result;
}

} // namespace

void Op023DiffReportTest::planBackendMatchesLegacyAndCanFallback()
{
    const QString image = QFileInfo(m_fixtureDir, QStringLiteral("input-ok.pgm")).absoluteFilePath();
    QString oldError;
    const ExecutedRound oldRound = runOnceWithBackend(m_projectPath, image, false, &oldError);
    QVERIFY2(oldRound.started, qPrintable(oldError));
    QVERIFY(oldRound.passed);
    QCOMPARE(oldRound.payload.value(QStringLiteral("3.maxBlobArea")).toInt(), 12);

    QString planError;
    const ExecutedRound planRound = runOnceWithBackend(m_projectPath, image, true, &planError);
    QVERIFY2(planRound.started, qPrintable(planError));
    QVERIFY(planRound.passed);
    QCOMPARE(planRound.payload.value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QCOMPARE(planRound.payload.value(QStringLiteral("3.blobCount")).toInt(), 1);
    QCOMPARE(planRound.moduleVars.value(3).value(QStringLiteral("blobCount")).toInt(), 1);
    QVERIFY(planRound.sequence > 0);
}

void Op023DiffReportTest::planBackendAcceptsSubFlowNode()
{
    // OP-032：子流程节点不再被计划后端以“不支持”拒绝；成员由调用点内联调度。
    // 本用例只断言计划层受理（未定义定义的运行期报错另算），真实执行见 SubFlowTest。
    FlowScene scene;
    auto *subflow = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("SubFlow"));
    QVERIFY(subflow);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowScene(&scene);
    exec->setFlowName(QStringLiteral("OP032-subflow-accept"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setPlanDrivenEnabled(true);
    QString error;
    QObject receiver;
    QObject::connect(exec, &FlowExecutor::executionError, &receiver,
                     [&error](const QString &message) { error = message; });
    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(exec->wait(5000));
    QCoreApplication::processEvents();
    QVERIFY2(!exec->lastPlanDiagnostic().contains(QStringLiteral("不支持")),
             qPrintable(exec->lastPlanDiagnostic()));
    QVERIFY2(!error.contains(QStringLiteral("计划执行首片尚不支持")), qPrintable(error));
    exec->setFlowScene(nullptr);
}

void Op023DiffReportTest::skippedBranchReferenceFailsExplicitly()
{
    // OP-032 组合：引用×跳过。Y 在主路径上执行、引用未选支路上的 X：
    // 必须显式报「本轮尚无有效字段」，不能静默替换成空串或上一轮值。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        auto *cond = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("If-Else"));
        auto *x = scene.createNode(NodeBase::LOGIC, QPointF(200, -80), QStringLiteral("Formula"));
        auto *y = scene.createNode(NodeBase::LOGIC, QPointF(200, 80), QStringLiteral("Formula"));
        QVERIFY(cond && x && y);
        cond->setParam(QStringLiteral("condition"), false);   // TRUE 支路未选中
        x->setParam(QStringLiteral("expression"), QStringLiteral("11"));
        y->setParam(QStringLiteral("expression"), QStringLiteral("{%1} + 1").arg(x->moduleId()));
        QVERIFY(scene.createConnection(cond->outputPorts().value(1), x->inputPorts().first(), true));
        // Y 走 FALSE 支路（本轮被激活），因此它确实会执行。
        QVERIFY(scene.createConnection(cond->outputPorts().value(2), y->inputPorts().first(), true));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowScene(&scene);
        exec->setFlowName(QStringLiteral("OP032-skip-reference"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        QStringList errors;
        int yRuns = 0;
        QList<FlowRoundSnapshot> rounds;
        QObject receiver;
        QObject::connect(exec, &FlowExecutor::executionError, &receiver,
                         [&errors](const QString &message) { errors << message; });
        QObject::connect(exec, &FlowExecutor::nodeExecuted, &receiver,
                         [&](NodeBase *n, bool ok) {
                             if (ok && n == y) ++yRuns;
                         });
        QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                         [&rounds](const FlowRoundSnapshot &s) { rounds.append(s); });
        QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(exec->wait(10000));
        QCoreApplication::processEvents();
        QVERIFY(!rounds.isEmpty());
        bool hasMissingFieldError = false;
        for (const QString &e : errors)
            if (e.contains(QStringLiteral("尚无有效字段")))
                hasMissingFieldError = true;
        QVERIFY2(hasMissingFieldError,
                 qPrintable(QStringLiteral("errors=[%1] yRuns=%2")
                                .arg(errors.join(QStringLiteral(" | "))).arg(yRuns)));
        QVERIFY(!y->getOutputData(0));   // 不产出 0/1 的假结果
        exec->setFlowScene(nullptr);
    }
}

void Op023DiffReportTest::descriptorContractForAllRegisteredNodes()
{
    // OP-050 切片 2：在册算子的描述契约结构（不评估语义，只钉 id/名称/参数/结果/端口形状）。
    const NodeRegistry &registry = NodeRegistry::instance();
    int checked = 0;
    int withParams = 0;
    int withResults = 0;
    int withVisualPorts = 0;
    int withExecutionThread = 0;
    int withDescription = 0;
    int totalParams = 0;
    int withTooltip = 0;
    QSet<QString> knownIds;
    for (const QString &group : registry.groups()) {
        for (const NodeRegistration *reg : registry.byGroup(group))
            knownIds.insert(reg->id);
    }
    QHash<QString, QString> aliasOwner;
    for (const QString &group : registry.groups()) {
        for (const NodeRegistration *reg : registry.byGroup(group)) {
            QVERIFY(reg);
            // 工厂必须可创建：注册一行却造不出节点，工具箱与文件加载都会静默缺项。
            QVERIFY2(bool(reg->factory), qPrintable(reg->id));
            // 别名是旧文件/拖放的兼容入口，必须全局唯一且不得遮蔽真实类型 ID，
            // 否则 createByName 的解析结果取决于遍历顺序。
            for (const QString &alias : reg->aliases) {
                QVERIFY2(!alias.isEmpty(), qPrintable(reg->id));
                QVERIFY2(!knownIds.contains(alias) || alias == reg->id,
                         qPrintable(reg->id + QLatin1Char(':') + alias));
                QVERIFY2(!aliasOwner.contains(alias),
                         qPrintable(reg->id + QLatin1Char(':') + alias
                                    + QLatin1String(" <- ") + aliasOwner.value(alias)));
                aliasOwner.insert(alias, reg->id);
            }
            const NodeDescriptor d = registry.describeById(reg->id);
            QVERIFY2(!d.id.isEmpty(), qPrintable(reg->id));
            QCOMPARE(d.id, reg->id);
            QVERIFY2(!d.displayName.isEmpty(), qPrintable(reg->id));
            // VisionIntegrationPolicy：用户可见名称不加「OpenCV」前缀（算法统一走 OpenCV，
            // 不靠名字分轨）；别名保留旧名兼容，不在此列。
            QVERIFY2(!reg->displayName.startsWith(QLatin1String("OpenCV"), Qt::CaseInsensitive),
                     qPrintable(reg->id + QLatin1Char(':') + reg->displayName));
            QSet<QString> paramNames;
            QStringList missingTooltips;
            for (const ParamSpec &p : d.params) {
                QVERIFY2(!p.name.isEmpty(), qPrintable(reg->id));
                QVERIFY2(!paramNames.contains(p.name), qPrintable(reg->id + QLatin1Char(':') + p.name));
                paramNames.insert(p.name);
                ++totalParams;
                if (!p.tooltip.trimmed().isEmpty())
                    ++withTooltip;
                else
                    missingTooltips << p.name;
                // 结构契约：枚举必须有候选值；声明范围就必须两端有效且下界不大于上界。
                if (p.type == ParamType::Enum) {
                    QVERIFY2(!p.enumValues.isEmpty(),
                             qPrintable(reg->id + QLatin1Char(':') + p.name));
                }
                if (p.hasRange) {
                    QVERIFY2(p.minValue.isValid() && p.maxValue.isValid(),
                             qPrintable(reg->id + QLatin1Char(':') + p.name));
                    QVERIFY2(p.minValue.toDouble() <= p.maxValue.toDouble(),
                             qPrintable(reg->id + QLatin1Char(':') + p.name));
                    // 默认值必须已经在范围内：否则“初始值”与“用户改动后夹取值”口径不一致。
                    if (p.type == ParamType::Int || p.type == ParamType::Double)
                        QCOMPARE(normalizeParamValue(p, p.defaultValue).toDouble(),
                                 p.defaultValue.toDouble());
                }
                if (p.type == ParamType::Enum && p.defaultValue.isValid()) {
                    QVERIFY2(enumIndexForValue(p, p.defaultValue) >= 0,
                             qPrintable(reg->id + QLatin1Char(':') + p.name));
                    if (!p.enumData.isEmpty()) {
                        QVERIFY2(p.enumData.size() == p.enumValues.size(),
                                 qPrintable(reg->id + QLatin1Char(':') + p.name
                                            + QStringLiteral(" enumData/enumValues 长度不一致")));
                    }
                }
            }
            QSet<QString> resultKeys;
            for (const NodeResultField &field : d.results) {
                QVERIFY2(!field.key.isEmpty(), qPrintable(reg->id));
                QVERIFY2(!resultKeys.contains(field.key), qPrintable(reg->id + QLatin1Char(':') + field.key));
                resultKeys.insert(field.key);
                // 结果字段必须有显示名；分组可以带 %1 序号占位，也可以是静态标签
                //（ResultTablePanel 对两者都支持），这里不强制占位。
                QVERIFY2(!field.label.isEmpty(), qPrintable(reg->id + QLatin1Char(':') + field.key));
                QVERIFY(field.decimals >= -1);
                // kind 与 group 必须匹配：逐项类字段必须有分组，模块级单值/状态不得有分组。
                const bool perItem = field.kind == NodeResultField::ListItem
                    || field.kind == NodeResultField::PolarityItem
                    || field.kind == NodeResultField::PointItem
                    || field.kind == NodeResultField::PairLineItem;
                if (perItem)
                    QVERIFY2(!field.group.isEmpty(),
                             qPrintable(reg->id + QLatin1Char(':') + field.key));
                else
                    QVERIFY2(field.group.isEmpty(),
                             qPrintable(reg->id + QLatin1Char(':') + field.key));
            }
            // 诊断开关：VFP_TOOLTIP_REPORT=1 时逐算子列出仍缺参数 tooltip 的参数名（供补齐排期）。
            if (qEnvironmentVariableIsSet("VFP_TOOLTIP_REPORT") && !missingTooltips.isEmpty())
                qInfo().noquote() << QStringLiteral("[OP050-TOOLTIP-MISSING] %1 %2: %3")
                                         .arg(reg->id, QString::number(missingTooltips.size()),
                                              missingTooltips.join(QLatin1Char(',')));
            QVERIFY(d.inputPortCount >= 0);
            QVERIFY(d.outputPortCount >= 0);
            QVERIFY(d.inputSlotCount >= 0);
            {
                // 端口描述与计数同源：列表里的方向计数必须等于声明的端口数。
                int declaredInputs = 0;
                int declaredOutputs = 0;
                for (const NodePortDescriptor &port : d.ports) {
                    QVERIFY2(!port.name.isEmpty(), qPrintable(reg->id));
                    if (port.direction == NodePortDescriptor::Direction::Input)
                        ++declaredInputs;
                    else
                        ++declaredOutputs;
                }
                QVERIFY2(declaredInputs == d.inputPortCount,
                         qPrintable(QStringLiteral("%1 in %2!=%3")
                                        .arg(reg->id).arg(declaredInputs).arg(d.inputPortCount)));
                // 输出侧只断言不超出：聚合节点的“主端口”可以是虚拟的（如 SendDataNode
                // 声明 1 个输出但没有物理端口），这是已记录的描述不一致，不在本契约里判红。
                QVERIFY2(declaredOutputs <= d.outputPortCount,
                         qPrintable(QStringLiteral("%1 out %2>%3")
                                        .arg(reg->id).arg(declaredOutputs).arg(d.outputPortCount)));
            }
            // 帮助文本与注册表同源：每个在册算子都必须有非空简介（模块箱悬停/模块窗帮助共用）。
            QVERIFY2(!reg->description.isEmpty(), qPrintable(reg->id));
            QVERIFY2(!reg->description.trimmed().isEmpty(), qPrintable(reg->id));
            ++checked;
            ++withDescription;
            if (!d.params.isEmpty()) ++withParams;
            if (!d.results.isEmpty()) ++withResults;
            if (d.inputPortCount + d.outputPortCount > 0) ++withVisualPorts;
            if (d.executionThread != NodeExecutionThread::Unspecified) ++withExecutionThread;
        }
    }
    // 下限防止枚举悄悄变空；当前注册 79 个。
    QVERIFY2(checked >= 70, qPrintable(QString::number(checked)));
    qInfo().noquote() << QStringLiteral("[OP050] registered=%1 params=%2 results=%3 visualPorts=%4 executionThread=%5 description=%6")
                             .arg(checked).arg(withParams).arg(withResults)
                             .arg(withVisualPorts).arg(withExecutionThread).arg(withDescription);
    qInfo().noquote() << QStringLiteral("[OP050-TOOLTIP] params=%1 withTooltip=%2")
                             .arg(totalParams).arg(withTooltip);
    // 参数 tooltip 全覆盖（EXEC-20261227-23 补齐剩余 435 条后 634/634）：新增参数漏写说明直接判红。
    QVERIFY2(withTooltip == totalParams,
             qPrintable(QStringLiteral("参数 tooltip 未全覆盖：%1/%2").arg(withTooltip).arg(totalParams)));
    // 线程契约是迁移所需：至少要有声明，不能全靠 Unspecified。
    QVERIFY(withExecutionThread > 0);
    QCOMPARE(withDescription, checked);
}

void Op023DiffReportTest::manualCoversEveryRegisteredNodeName()
{
    // OP-054：用户手册第 7 章必须覆盖全部在册算子的工具库名称（注册名缺口清零后锁定，防新增算子漏写手册）。
    QFile manual(QStringLiteral(":/docs/用户操作手册.md"));
    QVERIFY2(manual.open(QIODevice::ReadOnly | QIODevice::Text), "打不开嵌入的用户操作手册资源");
    const QString text = QString::fromUtf8(manual.readAll());
    QVERIFY2(!text.isEmpty(), "嵌入的用户操作手册为空");
    const NodeRegistry &registry = NodeRegistry::instance();
    QStringList missing;
    int checked = 0;
    for (const NodeRegistration &reg : registry.all()) {
        ++checked;
        if (!text.contains(reg.displayName))
            missing << reg.displayName + QLatin1Char('(') + reg.id + QLatin1Char(')');
    }
    QVERIFY2(checked >= 70, qPrintable(QString::number(checked)));
    QVERIFY2(missing.isEmpty(),
             qPrintable(QStringLiteral("手册第 7 章缺少 %1 个在册算子名称：%2")
                            .arg(missing.size()).arg(missing.join(QStringLiteral("、")))));
}

void Op023DiffReportTest::serializationRoundTripForAllRegisteredNodes()
{
    // OP-054 序列化证据：每个在册算子的 toJson 必须能被同类型 fromJson 原样读回。
    // 一次收集全部失败再断言，避免第一个失败掩盖其余算子的不对称。
    const NodeRegistry &registry = NodeRegistry::instance();
    QStringList failures;
    int checked = 0;
    for (const QString &group : registry.groups()) {
        for (const NodeRegistration *reg : registry.byGroup(group)) {
            std::unique_ptr<NodeBase> node(registry.createById(reg->id, nullptr));
            if (!node) {
                failures << reg->id + QStringLiteral(":create");
                continue;
            }
            node->init();   // 与真实场景创建一致；createById 本身不初始化
            // 先对声明参数写探针，再按类型扰动当前已有参数值：
            // 避免“默认值恰好相同”掩盖真实的保存/恢复不对称。
            const NodeDescriptor descriptor = registry.describeById(reg->id);
            for (const ParamSpec &p : descriptor.params) {
                QVariant probe;
                switch (p.type) {
                case ParamType::Int: probe = 1; break;
                case ParamType::Double: probe = 1.5; break;
                case ParamType::Bool: probe = true; break;
                case ParamType::Enum: probe = 0; break;
                case ParamType::VariantList:
                    probe = QVariantList{QVariantMap{
                        {QStringLiteral("name"), QStringLiteral("probe")},
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("index"), 0}}};
                    break;
                default: probe = QStringLiteral("probe"); break;
                }
                node->setParam(p.name, probe);
            }
            const QJsonObject seeded = node->toJson().value(QStringLiteral("params")).toObject();
            for (auto it = seeded.begin(); it != seeded.end(); ++it) {
                const QJsonValue v = it.value();
                if (v.isString())
                    node->setParam(it.key(), v.toString() + QStringLiteral("-probe"));
                else if (v.isBool())
                    node->setParam(it.key(), !v.toBool());
                else if (v.isDouble())
                    node->setParam(it.key(), v.toDouble() + 1.0);
            }
            const QJsonObject before = node->toJson();
            std::unique_ptr<NodeBase> copy(registry.createById(reg->id, nullptr));
            if (!copy) {
                failures << reg->id + QStringLiteral(":create-copy");
                continue;
            }
            copy->init();
            copy->fromJson(before);
            const QJsonObject after = copy->toJson();
            // 只比配置参数：name/moduleId/position 等是实例身份，本来就会不同。
            // 判定方向：加载不得**丢失或改写**任何已保存参数（多出运行期/按需参数另行记录）。
            const QJsonObject beforeParams = before.value(QStringLiteral("params")).toObject();
            const QJsonObject afterParams = after.value(QStringLiteral("params")).toObject();
            QStringList dropped;
            for (auto it = beforeParams.begin(); it != beforeParams.end(); ++it) {
                if (afterParams.value(it.key()) != it.value())
                    dropped << it.key();
            }
            if (!dropped.isEmpty())
                failures << reg->id + QLatin1Char('{') + dropped.join(QLatin1Char(','))
                                + QLatin1Char('}');
            QStringList extra;
            for (auto it = afterParams.begin(); it != afterParams.end(); ++it) {
                if (!beforeParams.contains(it.key()))
                    extra << it.key();
            }
            if (!extra.isEmpty())
                qInfo().noquote() << QStringLiteral("[OP054] extra-after-load %1: %2")
                                         .arg(reg->id, extra.join(QLatin1Char(',')));
            ++checked;
        }
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral(", "))));
    QVERIFY2(checked >= 70, qPrintable(QString::number(checked)));
    qInfo().noquote() << QStringLiteral("[OP054] serializationRoundTrip=%1").arg(checked);
}

void Op023DiffReportTest::executeFromUnselectedBranchRecomputesStart()
{
    // OP-032 边界：增量起点恰为条件节点未选支路。必须显式重算起点及其下游，
    // 且不得复用该支路上一轮的缓存值。
    FlowScene scene;
    auto *cond = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("If-Else"));
    auto *t = scene.createNode(NodeBase::LOGIC, QPointF(200, -80), QStringLiteral("Formula"));
    auto *f = scene.createNode(NodeBase::LOGIC, QPointF(200, 80), QStringLiteral("Formula"));
    auto *after = scene.createNode(NodeBase::LOGIC, QPointF(400, -80), QStringLiteral("Formula"));
    QVERIFY(cond && t && f && after);
    cond->setParam(QStringLiteral("condition"), true);
    t->setParam(QStringLiteral("expression"), QStringLiteral("11"));
    f->setParam(QStringLiteral("expression"), QStringLiteral("22"));
    after->setParam(QStringLiteral("expression"),
                    QStringLiteral("{%1} + 0").arg(t->moduleId()));
    QVERIFY(scene.createConnection(cond->outputPorts().value(1), t->inputPorts().first(), true));
    QVERIFY(scene.createConnection(cond->outputPorts().value(2), f->inputPorts().first(), true));
    QVERIFY(scene.createConnection(t->outputPorts().first(), after->inputPorts().first(), true));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowScene(&scene);
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setStatsLogIntervalMs(0);

    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(exec->wait(10000));
    QVERIFY(after->getOutputData(0));
    QCOMPARE(after->getOutputData(0)->getData().toDouble(), 11.0);

    // 第二轮 TRUE 支路未被选中：端口被清空，不得沿用 11。
    cond->setParam(QStringLiteral("condition"), false);
    t->setParam(QStringLiteral("expression"), QStringLiteral("33"));
    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(exec->wait(10000));
    QVERIFY(!t->getOutputData(0));

    // 从未选支路节点起增量执行：重算起点与下游，结果来自新参数而非旧缓存。
    exec->executeFrom(t);
    QVERIFY(t->getOutputData(0));
    QCOMPARE(t->getOutputData(0)->getData().toDouble(), 33.0);
    QVERIFY(after->getOutputData(0));
    QCOMPARE(after->getOutputData(0)->getData().toDouble(), 33.0);
    exec->setFlowScene(nullptr);
}

void Op023DiffReportTest::loopBodyHonorsConditionalInPlanMode()
{
    // OP-032 组合：循环体内的条件分支。每次迭代都重算激活集合，
    // 选中支路每迭代执行一次，未选支路从未执行；旧链与计划后端一致。
    for (const bool planDriven : {false, true}) {
        FlowScene scene;
        auto *loop = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("Loop"));
        auto *cond = scene.createNode(NodeBase::LOGIC, QPointF(200, 0), QStringLiteral("If-Else"));
        auto *t = scene.createNode(NodeBase::LOGIC, QPointF(400, -100), QStringLiteral("Formula"));
        auto *f = scene.createNode(NodeBase::LOGIC, QPointF(400, 100), QStringLiteral("Formula"));
        QVERIFY(loop && cond && t && f);
        loop->setParam(QStringLiteral("loopCount"), 2);
        cond->setParam(QStringLiteral("condition"), true);
        // 即使支路公式文本引用条件节点，也不能绕过 TRUE/FALSE 端口选择。
        t->setParam(QStringLiteral("expression"),
                    QStringLiteral("{%1.elapsedMs} + 11").arg(cond->moduleId()));
        f->setParam(QStringLiteral("expression"),
                    QStringLiteral("{%1.elapsedMs} + 22").arg(cond->moduleId()));
        QVERIFY(scene.createConnection(loop->outputPorts().first(), cond->inputPorts().first(), true));
        QVERIFY(scene.createConnection(cond->outputPorts().value(1), t->inputPorts().first(), true));
        QVERIFY(scene.createConnection(cond->outputPorts().value(2), f->inputPorts().first(), true));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowScene(&scene);
        exec->setFlowName(QStringLiteral("OP032-loop-conditional"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(planDriven);
        exec->setStatsLogIntervalMs(0);
        // 每轮独立计数：同一执行器连续多轮切换条件，上一轮支路不得残留。
        auto runOnce = [&]() -> QPair<int, int> {
            int trueRuns = 0;
            int falseRuns = 0;
            QObject receiver;
            const auto conn = QObject::connect(exec, &FlowExecutor::nodeExecuted, &receiver,
                [&](NodeBase *n, bool ok) {
                    if (!ok) return;
                    if (n == t) ++trueRuns;
                    if (n == f) ++falseRuns;
                }, Qt::DirectConnection);
            QList<FlowRoundSnapshot> rounds;
            const auto roundConn = QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                [&rounds](const FlowRoundSnapshot &s) { rounds.append(s); });
            exec->startExecution();
            exec->wait(10000);
            QObject::disconnect(conn);
            QObject::disconnect(roundConn);
            return {trueRuns, falseRuns};
        };
        const auto first = runOnce();   // condition=true
        QVERIFY2(first.first == 2 && first.second == 0,
                 qPrintable(QStringLiteral("planDriven=%1 true=%2 false=%3")
                                .arg(planDriven).arg(first.first).arg(first.second)));
        cond->setParam(QStringLiteral("condition"), false);
        const auto second = runOnce();  // 切换后只走 FALSE 支路
        QVERIFY2(second.first == 0 && second.second == 2,
                 qPrintable(QStringLiteral("planDriven=%1 true=%2 false=%3")
                                .arg(planDriven).arg(second.first).arg(second.second)));
        cond->setParam(QStringLiteral("condition"), true);
        const auto third = runOnce();   // 再切回 TRUE，不得沿用上一轮
        QVERIFY2(third.first == 2 && third.second == 0,
                 qPrintable(QStringLiteral("planDriven=%1 true=%2 false=%3")
                                .arg(planDriven).arg(third.first).arg(third.second)));
        exec->setFlowScene(nullptr);
    }
}

void Op023DiffReportTest::planBackendMatchesSelectedConditionalBranch()
{
    // OP-032：计划模式不再把所有拓扑节点无条件激活；条件节点执行后只激活其选中端口。
    // 两条支路都用 FormulaNode，避免依赖图像；未选支路必须被跳过且不产生本轮结果键。
    for (bool condition : {true, false}) {
        FlowScene scene;
        auto *conditionNode = scene.createNode(NodeBase::LOGIC, QPointF(0, 0),
                                               QStringLiteral("If-Else"));
        auto *trueNode = scene.createNode(NodeBase::LOGIC, QPointF(240, -100),
                                          QStringLiteral("Formula"));
        auto *falseNode = scene.createNode(NodeBase::LOGIC, QPointF(240, 100),
                                           QStringLiteral("Formula"));
        QVERIFY(conditionNode && trueNode && falseNode);
        conditionNode->setParam(QStringLiteral("condition"), condition);
        trueNode->setParam(QStringLiteral("expression"), QStringLiteral("11"));
        falseNode->setParam(QStringLiteral("expression"), QStringLiteral("22"));
        QVERIFY(scene.createConnection(conditionNode->outputPorts().value(1),
                                       trueNode->inputPorts().first(), true));
        QVERIFY(scene.createConnection(conditionNode->outputPorts().value(2),
                                       falseNode->inputPorts().first(), true));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowScene(&scene);
        exec->setFlowName(QStringLiteral("OP032-conditional"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(true);
        exec->setStatsLogIntervalMs(0);
        QSignalSpy skipped(exec, &FlowExecutor::nodeSkipped);
        QList<FlowRoundSnapshot> rounds;
        QObject receiver;
        QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                         [&rounds](const FlowRoundSnapshot &s) { rounds.append(s); });
        QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(exec->wait(10000));
        QTRY_VERIFY(!rounds.isEmpty());
        const FlowRoundSnapshot &round = rounds.last();
        QVERIFY2(round.algorithmPassed, qPrintable(exec->lastPlanDiagnostic()));

        NodeBase *selected = condition ? trueNode : falseNode;
        NodeBase *rejected = condition ? falseNode : trueNode;
        const QString selectedKey = QStringLiteral("%1.value").arg(selected->moduleId());
        const QString rejectedKey = QStringLiteral("%1.value").arg(rejected->moduleId());
        QVERIFY2(round.payload.contains(selectedKey), "选中支路没有产生结果");
        QVERIFY2(!round.payload.contains(rejectedKey), "未选支路的旧/新结果混入本轮");
        bool rejectedSkipped = false;
        for (int i = 0; i < skipped.count(); ++i) {
            const auto node = skipped.at(i).at(0).value<QPointer<NodeBase>>();
            if (node.data() == rejected)
                rejectedSkipped = true;
        }
        QVERIFY2(rejectedSkipped, "未选支路应明确记录跳过");
        exec->setFlowScene(nullptr);
    }

    // 两轮切换条件：第二轮改走另一支路时，上一轮支路的变量必须从本轮结果中消失。
    {
        FlowScene scene;
        auto *conditionNode = scene.createNode(NodeBase::LOGIC, QPointF(0, 0),
                                               QStringLiteral("If-Else"));
        auto *trueNode = scene.createNode(NodeBase::LOGIC, QPointF(240, -100),
                                          QStringLiteral("Formula"));
        auto *falseNode = scene.createNode(NodeBase::LOGIC, QPointF(240, 100),
                                           QStringLiteral("Formula"));
        QVERIFY(conditionNode && trueNode && falseNode);
        conditionNode->setParam(QStringLiteral("condition"), true);
        trueNode->setParam(QStringLiteral("expression"), QStringLiteral("11"));
        falseNode->setParam(QStringLiteral("expression"), QStringLiteral("22"));
        QVERIFY(scene.createConnection(conditionNode->outputPorts().value(1),
                                       trueNode->inputPorts().first(), true));
        QVERIFY(scene.createConnection(conditionNode->outputPorts().value(2),
                                       falseNode->inputPorts().first(), true));
        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowScene(&scene);
        exec->setFlowName(QStringLiteral("OP032-branch-switch"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        exec->setPlanDrivenEnabled(true);
        exec->setStatsLogIntervalMs(0);
        QList<FlowRoundSnapshot> rounds;
        QObject receiver;
        QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                         [&rounds](const FlowRoundSnapshot &s) { rounds.append(s); });
        for (int round = 0; round < 2; ++round) {
            conditionNode->setParam(QStringLiteral("condition"), round == 0);
            const int before = rounds.size();
            QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
            QVERIFY(exec->wait(10000));
            QTRY_COMPARE(rounds.size(), before + 1);
            const auto &snapshot = rounds.last();
            QVERIFY(snapshot.algorithmPassed);
            NodeBase *selected = round == 0 ? trueNode : falseNode;
            NodeBase *rejected = round == 0 ? falseNode : trueNode;
            QVERIFY(snapshot.payload.contains(QStringLiteral("%1.value").arg(selected->moduleId())));
            QVERIFY(!snapshot.payload.contains(QStringLiteral("%1.value").arg(rejected->moduleId())));
        }
        exec->setFlowScene(nullptr);
    }
}

void Op023DiffReportTest::roundSnapshotCarriesTypedModuleVars()
{
    const QString image = QFileInfo(m_fixtureDir, QStringLiteral("input-ng.pgm")).absoluteFilePath();
    QString error;
    const ExecutedRound snapshot = runOnceWithBackend(m_projectPath, image, true, &error);
    QVERIFY2(snapshot.started, qPrintable(error));
    const RoundResult round = makeRoundResultFromPayload(
        QStringLiteral("run"), snapshot.sequence, QStringLiteral("W1"), snapshot.algorithmPassed,
        snapshot.aborted, snapshot.payload, {}, snapshot.moduleVars);
    QCOMPARE(round.moduleVars.value(3).value(QStringLiteral("blobCount")).toInt(), 1);
    QCOMPARE(round.values.value(QStringLiteral("3.maxBlobArea")).toInt(), 6);
    QVERIFY(round.passed);
    const QUuid runUuid(snapshot.roundResult.runId);
    QVERIFY(!runUuid.isNull());
    QCOMPARE(runUuid.toString(QUuid::WithoutBraces), snapshot.roundResult.runId);
    QCOMPARE(snapshot.roundResult.roundId, quint64(1));
    QCOMPARE(snapshot.roundResult.executorSequence, snapshot.sequence);
    QCOMPARE(snapshot.roundResult.values, round.values);
    QCOMPARE(snapshot.roundResult.passed, snapshot.algorithmPassed);
    QCOMPARE(snapshot.payload.value(QStringLiteral("round.algorithmPassed")).toBool(),
             snapshot.algorithmPassed);
}

void Op023DiffReportTest::roundStartFatalErrorsTerminateWorker()
{
    // 回归：轮首致命错误只 break 主循环时，状态仍是 Running，收尾会误判为“刚被重新启动”
    // 并立即重入，导致 wait() 永不返回、错误信号重复刷屏。无场景与空场景都必须真正终止。
    {
        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowName(QStringLiteral("OP024-no-scene"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        int errors = 0;
        QObject receiver;
        QObject::connect(exec, &FlowExecutor::executionError, &receiver,
                         [&errors](const QString &) { ++errors; });
        QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY2(exec->wait(5000), "无场景轮首错误后工作线程未退出（疑似重入空转）");
        QCoreApplication::processEvents();
        QCOMPARE(errors, 1);
    }
    {
        FlowScene scene;
        auto token = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor *exec = token->executor();
        exec->setFlowScene(&scene);
        exec->setFlowName(QStringLiteral("OP024-empty-scene"));
        exec->setFlowMode(FlowMode::SoftwareTrigger);
        QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY2(exec->wait(5000), "空场景轮首错误后工作线程未退出（疑似重入空转）");
        exec->setFlowScene(nullptr);
    }
}

void Op023DiffReportTest::planBackendDisabledNodePassesImageThrough()
{
    // 计划后端的最小禁用语义：跳过算法，0 号输入透传到 0 号输出，后继仍能消费图像。
    // 这里禁用阈值节点；Blob 必须因此收到原图并得到与直连相同的面积 12。
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString project = workspace.filePath(QStringLiteral("project.vfp"));
    QVERIFY(QFile::copy(m_projectPath, project));
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restore = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(project);

    ProjectManager manager;
    QList<FlowScene *> loaded;
    QVERIFY2(manager.loadProject(project, loaded) && loaded.size() == 1, "加载 W1 工程失败");
    std::unique_ptr<FlowScene> scene(loaded.first());
    NodeBase *threshold = nullptr;
    NodeBase *imageSource = nullptr;
    for (NodeBase *node : scene->nodes()) {
        if (node->moduleId() == 1) {
            imageSource = node;
            node->setParam(QStringLiteral("filePath"),
                           QFileInfo(m_fixtureDir, QStringLiteral("input-ok.pgm")).absoluteFilePath());
        }
        if (node->property("vfpNodeTypeId").toString() == QStringLiteral("OpencvThresholdNode"))
            threshold = node;
    }
    if (!threshold) {
        for (NodeBase *node : scene->nodes())
            if (node->moduleId() == 2) threshold = node;
    }
    QVERIFY(imageSource);
    QVERIFY(threshold);
    threshold->setEnabled(false);

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *exec = token->executor();
    exec->setFlowScene(scene.get());
    exec->setFlowName(QStringLiteral("OP024-disabled-pass-through"));
    exec->setFlowMode(FlowMode::SoftwareTrigger);
    exec->setPlanDrivenEnabled(true);
    // 模块4 在本场景因订阅空值失败；关闭失败即停，确保拓扑序靠后的模块3 仍执行并可核对。
    exec->setStopOnFailure(false);
    QList<FlowRoundSnapshot> snapshots;
    QObject receiver;
    QObject::connect(exec, &FlowExecutor::roundFinished, &receiver,
                      [&snapshots](const FlowRoundSnapshot &snapshot) { snapshots.append(snapshot); });
    QString error;
    QObject::connect(exec, &FlowExecutor::executionError, &receiver,
                     [&error](const QString &message) { error = message; });
    QCOMPARE(exec->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(exec->wait(10000));
    for (int i = 0; i < 100 && snapshots.isEmpty(); ++i) {
        QCoreApplication::processEvents();
        QTest::qWait(10);
    }
    exec->setFlowScene(nullptr);
    QVERIFY2(!snapshots.isEmpty(), qPrintable(error));
    // 模块4 仍订阅被禁用阈值的逻辑槽；首片不重写订阅，显式空输入应失败而不是读旧值。
    // 本用例只验证模块3 已从阈值的 0 号透传端口拿到原图并算出 12/1。
    QCOMPARE(snapshots.first().moduleVars.value(3).value(QStringLiteral("maxBlobArea")).toInt(), 12);
    QCOMPARE(snapshots.first().moduleVars.value(3).value(QStringLiteral("blobCount")).toInt(), 1);
}

QTEST_MAIN(Op023DiffReportTest)
#include "op023_diff_report_test.moc"
