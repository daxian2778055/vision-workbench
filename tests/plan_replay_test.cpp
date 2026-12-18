// OP-020：无界面回放腿。QCoreApplication 下直接构造在册算子，按 ExecutionPlan 执行，
// 不创建 FlowScene / FlowExecutor，不读全局 current executor。
#include <QtTest>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QObject>
#include <QSharedPointer>
#include <QScopeGuard>
#include "ExecutionPlan.h"
#include "NodeRegistry.h"
#include "ClassifyNode.h"
#include "DataObject.h"
#include "SendEvent.h"
#include "ProjectPaths.h"
#include "PureOperators.h"
#include "RoundResult.h"
#include <opencv2/imgcodecs.hpp>
#include <limits>

using namespace vfp::domain;

class PlanReplayTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void guilessW1Replay();
    void twoRoundsNoResidue();
    void missingImageIsRed();
    void pureLayerMatchesNodes();
    void classifyRejectsInvalidNumberInsteadOfMid();
    void bundledExampleReplays();

private:
    QString m_fixtureDir;
    QJsonArray m_cases;
    QJsonArray m_fields;
    QString m_previousAnchor;
    QString m_anchor;
};

void PlanReplayTest::initTestCase()
{
    registerAllNodes();
    const QString projectPath = QFINDTESTDATA("fixtures/w1/project.vfp");
    m_fixtureDir = QFileInfo(projectPath).absolutePath();
    m_anchor = projectPath;   // 锚必须是方案文件路径，不是目录
    const QString contractPath = QFINDTESTDATA("fixtures/w1/contract.json");
    QFile file(contractPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto contract = QJsonDocument::fromJson(file.readAll()).object();
    m_cases = contract.value(QStringLiteral("cases")).toArray();
    m_fields = contract.value(QStringLiteral("fields")).toArray();
    m_previousAnchor = ProjectPaths::currentSchemeFilePath();
    ProjectPaths::setCurrentSchemeFilePath(m_anchor);
}

void PlanReplayTest::cleanupTestCase()
{
    ProjectPaths::setCurrentSchemeFilePath(m_previousAnchor);
}

namespace {
struct ReplayChain {
    QObject owner;
    QHash<NodeUid, NodeBase *> nodes;
    QHash<NodeUid, QSharedPointer<DataObject>> outputs;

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

    ~ReplayChain()
    {
        // 节点是 owner 的子对象，随 owner 一起析构
    }

    bool runRound(const ExecutionPlan &plan)
    {
        outputs.clear();
        for (const auto &p : plan.nodes) {
            NodeBase *n = nodes.value(p.uid, nullptr);
            if (!n) return false;
            // 每轮显式清输入，无源边也要写 null（对齐 FlowExecutor::propagateData）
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
                // 禁用节点不跑算法，但把 0 号输入透传到 0 号输出，保持下游数据连续；
                // 这是新核最小串行语义，分支/多输出节点的完整透传留 OP-032。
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

QByteArray expectedBytes(const QJsonArray &fields, const QVariantMap &values)
{
    BytePackSendEvent event(QStringLiteral("w1-replay"), QStringLiteral("unused"));
    QJsonObject json = event.toJson();
    json[QStringLiteral("fields")] = fields;
    event.fromJson(json);
    return event.packData(values);
}
}

void PlanReplayTest::guilessW1Replay()
{
    QFile file(QFINDTESTDATA("fixtures/w1/project.vfp"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(file.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan plan = compilePlan(fromLegacySceneJson(scene), cfg);
    QVERIFY(validatePlan(plan));

    ReplayChain chain(plan);
    QCOMPARE(chain.nodes.size(), 4);
    for (const auto &value : m_cases) {
        const auto row = value.toObject();
        NodeBase *source = chain.nodes.value(plan.nodes.first().uid);
        QVERIFY(source);
        source->setParam(QStringLiteral("filePath"),
                         row.value(QStringLiteral("image")).toString());
        QVERIFY2(chain.runRound(plan), qPrintable(row.value(QStringLiteral("id")).toString()));

        NodeBase *threshold = chain.nodes.value(plan.nodes[1].uid);
        NodeBase *blob = chain.nodes.value(plan.nodes[2].uid);
        NodeBase *cls = chain.nodes.value(plan.nodes[3].uid);
        const int area = row.value(QStringLiteral("area")).toInt();
        const int count = row.value(QStringLiteral("count")).toInt();
        QCOMPARE(threshold->getParam(QStringLiteral("foregroundPixels")).toInt(), area);
        QCOMPARE(blob->getParam(QStringLiteral("maxBlobArea")).toInt(), area);
        QCOMPARE(blob->getParam(QStringLiteral("blobCount")).toInt(), count);
        auto out = cls->getOutputData(0);
        QVERIFY(out);
        QCOMPARE(out->getData().toString(), row.value(QStringLiteral("category")).toString());

        // OP-022：轮末结果直接由本轮实际节点参数采集，禁止测试手写模块值。
        QHash<int, QVariantMap> moduleVars;
        for (const auto &p : plan.nodes) {
            NodeBase *node = chain.nodes.value(p.uid);
            if (!node) continue;
            QVariantMap vars;
            const QList<QString> keys = node->getAllParamNames();
            for (const QString &key : keys) {
                const QVariant value = node->getParam(key);
                if (value.isValid() && !value.isNull())
                    vars.insert(key, value);
            }
            moduleVars.insert(p.moduleId, vars);
        }
        const auto round = vfp::domain::makeRoundResult(
            QStringLiteral("W1-RUN"), 1, QStringLiteral("W1"), true, false,
            QVariantMap(), moduleVars);
        const QVariantMap payload = vfp::domain::machineValues(round);
        QCOMPARE(payload.value(QStringLiteral("3.maxBlobArea")).toInt(), area);
        QCOMPARE(payload.value(QStringLiteral("3.blobCount")).toInt(), count);
        QCOMPARE(QString::fromLatin1(expectedBytes(m_fields, payload).toHex()),
                 row.value(QStringLiteral("expectedHex")).toString());
    }
}

void PlanReplayTest::twoRoundsNoResidue()
{
    QFile file(QFINDTESTDATA("fixtures/w1/project.vfp"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(file.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan plan = compilePlan(fromLegacySceneJson(scene), cfg);
    ReplayChain chain(plan);
    NodeBase *source = chain.nodes.value(plan.nodes.first().uid);
    NodeBase *threshold = chain.nodes.value(plan.nodes[1].uid);
    NodeBase *blob = chain.nodes.value(plan.nodes[2].uid);

    source->setParam(QStringLiteral("filePath"), QStringLiteral("input-ok.pgm"));
    QVERIFY(chain.runRound(plan));
    QCOMPARE(threshold->getParam(QStringLiteral("foregroundPixels")).toInt(), 12);

    source->setParam(QStringLiteral("filePath"), QStringLiteral("input-empty.pgm"));
    QVERIFY(chain.runRound(plan));
    QCOMPARE(threshold->getParam(QStringLiteral("foregroundPixels")).toInt(), 0);
    QCOMPARE(blob->getParam(QStringLiteral("blobCount")).toInt(), 0);
    // W1 有 2→3 这条边：Blob 输入应是本轮阈值算子的新输出，而不是上一轮残留
    QVERIFY(!blob->getInputData(0).isNull());
    QCOMPARE(blob->getInputData(0).data(), threshold->getOutputData(0).data());

    // OP-022：本轮缺值不得沿用上一轮的 12；0 是有效值但必须来自本轮
    QHash<int, QVariantMap> emptyModules;
    QVariantMap emptyBlob;
    emptyBlob[QStringLiteral("maxBlobArea")] = blob->getParam(QStringLiteral("maxBlobArea")).toDouble();
    emptyModules.insert(3, emptyBlob);
    const auto second = vfp::domain::makeRoundResult(
        QStringLiteral("W1-RUN"), 2, QStringLiteral("W1"), true, false,
        QVariantMap(), emptyModules);
    QCOMPARE(second.values.value(QStringLiteral("3.maxBlobArea")).toDouble(), 0.0);
    QHash<int, QVariantMap> noValueModules;
    noValueModules.insert(3, QVariantMap());
    const auto missing = vfp::domain::makeRoundResult(
        QStringLiteral("W1-RUN"), 3, QStringLiteral("W1"), true, false,
        QVariantMap(), noValueModules);
    QVERIFY(!missing.values.contains(QStringLiteral("3.maxBlobArea")));
    QVERIFY(!vfp::domain::machineValues(missing).contains(QStringLiteral("3.maxBlobArea")));
}

void PlanReplayTest::missingImageIsRed()
{
    QFile file(QFINDTESTDATA("fixtures/w1/project.vfp"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(file.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan plan = compilePlan(fromLegacySceneJson(scene), cfg);
    ReplayChain chain(plan);
    NodeBase *source = chain.nodes.value(plan.nodes.first().uid);
    source->setParam(QStringLiteral("filePath"), QStringLiteral("no-such-image.pgm"));
    QVERIFY(!chain.runRound(plan));
    QVERIFY(!source->getParam(QStringLiteral("lastError")).toString().isEmpty());
}

void PlanReplayTest::pureLayerMatchesNodes()
{
    QFile file(QFINDTESTDATA("fixtures/w1/project.vfp"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(file.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan plan = compilePlan(fromLegacySceneJson(scene), cfg);
    ReplayChain chain(plan);
    NodeBase *source = chain.nodes.value(plan.nodes.first().uid);
    NodeBase *threshold = chain.nodes.value(plan.nodes[1].uid);
    NodeBase *cls = chain.nodes.value(plan.nodes[3].uid);
    NodeBase *blob = chain.nodes.value(plan.nodes[2].uid);

    const QString imagePath = QFileInfo(QFINDTESTDATA("fixtures/w1/input-ok.pgm"))
                                  .absoluteFilePath();
    source->setParam(QStringLiteral("filePath"), imagePath);
    QVERIFY(chain.runRound(plan));

    const cv::Mat gray = cv::imread(imagePath.toLocal8Bit().constData(), cv::IMREAD_GRAYSCALE);
    QVERIFY(!gray.empty());
    const auto pure = vfp::operators::thresholdHard(gray, 128, 255, cv::Mat());
    QVERIFY(pure.ok);
    QCOMPARE(pure.foregroundPixels,
             threshold->getParam(QStringLiteral("foregroundPixels")).toInt());

    // 分类节点的真实输入是 Blob 聚合结果的主值（面积），不是阈值像素数。
    // W1 单 Blob 时两者恰好相等；对照必须显式使用同一个输入值，避免巧合掩盖接错值。
    const double classifyInput =
        blob->getOutputData(0) && blob->getOutputData(0)->hasMeasureResult()
            ? blob->getOutputData(0)->getMeasureResult().value
            : blob->getParam(QStringLiteral("maxBlobArea")).toDouble();

    QVector<vfp::operators::BlobCandidateView> views;
    vfp::operators::BlobCandidateView one;
    one.area = 12.0;
    views.append(one);
    const auto blobSummary = vfp::operators::summarizeBlobs(views);
    QCOMPARE(blobSummary.count, 1);
    QCOMPARE(blobSummary.maxArea,
             blob->getParam(QStringLiteral("maxBlobArea")).toDouble());

    const auto loaded = vfp::operators::readLocalImage(imagePath, false);
    QVERIFY(loaded.ok);
    QCOMPARE(loaded.image.Width(), gray.cols);
    QCOMPARE(loaded.image.Height(), gray.rows);

    vfp::operators::ClassifyParams params;
    params.low = 10.0;
    params.high = 14.0;
    params.nameLow = QStringLiteral("NG");
    params.nameMid = QStringLiteral("OK");
    params.nameHigh = QStringLiteral("NG");
    const auto classified = vfp::operators::classify(true, classifyInput, params);
    QVERIFY2(classified.valid, qPrintable(classified.error));
    auto out = cls->getOutputData(0);
    QVERIFY(out);
    QCOMPARE(classified.category, out->getData().toString());

    // 0 是有效数值，应正常落入区间；缺值/NaN 必须显式失败，不能伪装成“中/OK”。
    const auto zero = vfp::operators::classify(true, 0.0, params);
    QVERIFY(zero.valid);
    QCOMPARE(zero.category, QStringLiteral("NG"));
    QVERIFY(!vfp::operators::classify(false, 0.0, params).valid);
    QVERIFY(!vfp::operators::classify(true, std::numeric_limits<double>::quiet_NaN(), params).valid);
}

void PlanReplayTest::classifyRejectsInvalidNumberInsteadOfMid()
{
    ClassifyNode node;
    node.init();
    node.setParam(QStringLiteral("thresholdLow"), 10.0);
    node.setParam(QStringLiteral("thresholdHigh"), 14.0);
    node.setParam(QStringLiteral("nameLow"), QStringLiteral("NG"));
    node.setParam(QStringLiteral("nameMid"), QStringLiteral("OK"));
    node.setParam(QStringLiteral("nameHigh"), QStringLiteral("NG"));

    // 有数据对象，但 Measure 无效：primaryNumber() 返回 ok=false，不能输出 OK。
    MeasureResult invalid;
    invalid.type = QStringLiteral("blob");
    invalid.valid = false;
    auto measure = QSharedPointer<DataObject>::create();
    measure->setMeasureResult(invalid);
    node.setInputData(0, measure);
    QVERIFY(!node.execute());
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("没有有效数值")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(!node.getOutputData(0));

    // 非数值字符串同样不是有效输入。
    auto text = QSharedPointer<DataObject>::create(DataObject::DataType::String,
                                                   QVariant(QStringLiteral("not-a-number")));
    node.setInputData(0, text);
    QVERIFY(!node.execute());
    QVERIFY(!node.getOutputData(0));
}

// OP-054 示例工程验收：examples/ 里的内置示例必须能被真实计划编译器/无界面回放腿跑通。
// 数值由图像内容独立复算：16×12 图中央 6×4 白块 ⇒ 前景 24 像素、1 个 Blob、面积 24，
// 分类区间 [20,30] ⇒ OK。示例同时是“打开示例方案”菜单的随包内容（部署拷贝见 deploy.ps1）。
void PlanReplayTest::bundledExampleReplays()
{
    const QString projectPath = QFileInfo(QStringLiteral(SRC_DIR),
        QStringLiteral("examples/opencv_basics.vfp")).absoluteFilePath();
    QVERIFY2(QFileInfo::exists(projectPath), qPrintable(projectPath));
    QFile file(projectPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto scene = QJsonDocument::fromJson(file.readAll()).object()
                           .value(QStringLiteral("scenes")).toArray().at(0).toObject();

    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restore = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(projectPath);   // 相对图像路径以方案目录为锚

    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return !id.isEmpty(); };
    const ExecutionPlan plan = compilePlan(fromLegacySceneJson(scene), cfg);
    QVERIFY(validatePlan(plan));

    ReplayChain chain(plan);
    QCOMPARE(chain.nodes.size(), 4);
    NodeBase *source = nullptr;
    NodeBase *threshold = nullptr;
    NodeBase *blob = nullptr;
    NodeBase *cls = nullptr;
    for (const auto &p : plan.nodes) {
        NodeBase *n = chain.nodes.value(p.uid);
        if (p.typeId == QStringLiteral("MvsImageSourceNode")) source = n;
        else if (p.typeId == QStringLiteral("OpencvThresholdNode")) threshold = n;
        else if (p.typeId == QStringLiteral("OpencvBlobNode")) blob = n;
        else if (p.typeId == QStringLiteral("ClassifyNode")) cls = n;
    }
    QVERIFY2(source && threshold && blob && cls, "示例工程缺少预期节点类型");
    // 与 W1 回放腿同口径：文件路径显式喂给源节点，不依赖计划是否搬运 source 的顶层字段。
    source->setParam(QStringLiteral("filePath"), QStringLiteral("opencv_basics.pgm"));
    QVERIFY2(chain.runRound(plan), "示例工程回放失败");

    QCOMPARE(threshold->getParam(QStringLiteral("foregroundPixels")).toInt(), 24);
    QCOMPARE(blob->getParam(QStringLiteral("blobCount")).toInt(), 1);
    QCOMPARE(blob->getParam(QStringLiteral("maxBlobArea")).toInt(), 24);
    QVERIFY(cls->getOutputData(0));
    QCOMPARE(cls->getOutputData(0)->getData().toString(), QStringLiteral("OK"));
}

QTEST_GUILESS_MAIN(PlanReplayTest)
#include "plan_replay_test.moc"
