// OP-011：GraphDocument v1 的无界面单测。只用 QtCore/QtTest，不链接 vfp_core。
#include <QtTest>
#include <QFile>
#include "GraphDocument.h"

using namespace vfp::domain;

class GraphDocumentTest : public QObject
{
    Q_OBJECT
private slots:
    void constructWithoutScene();
    void jsonRoundTrip();
    void w1LegacyFixtureMigration();
    void duplicateIdsAreReported();
    void danglingEdge();
    void missingTypeId();
    void cycleRejected();
    void portBounds();
    void duplicateTopologyAndBindings();
    void digestStableAcrossLegacyHashOrder();
    void badVersionRejected();
    void legacyIdMapping();
    void legacyReferenceMigration();
    void ambiguousLegacyIdIsNotRemapped();
    void referenceTextCompat();
    void removeNodeDropsEdges();
    void legacySceneRejectsAmbiguousIds();
    void emptyProjectFixture();
};

void GraphDocumentTest::constructWithoutScene()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("MvsImageSourceNode"), 1, QStringLiteral("图像源"));
    const auto b = addNode(doc, QStringLiteral("OpencvThresholdNode"), 2, QStringLiteral("二值化"));
    QVERIFY(!a.isEmpty() && !b.isEmpty() && a != b);
    QCOMPARE(node(doc, a)->moduleId, 1);
    QCOMPARE(node(doc, b)->moduleId, 2);
    const auto e = addEdge(doc, a, 0, b, 0);
    QVERIFY(!e.isEmpty());
    QCOMPARE(edge(doc, e)->legacyFromId, 1);
    QCOMPARE(edge(doc, e)->legacyToId, 2);
    QVERIFY(isValid(doc));
}

void GraphDocumentTest::jsonRoundTrip()
{
    GraphDocument doc;
    doc.flowName = QStringLiteral("W1");
    const auto a = addNode(doc, QStringLiteral("OpencvBlobNode"), 3, QStringLiteral("Blob"));
    const auto b = addNode(doc, QStringLiteral("ClassifyNode"), 4, QStringLiteral("分类"));
    QJsonObject params;
    params[QStringLiteral("expr")] = QStringLiteral("{3.count}");
    QVERIFY(setNodeParams(doc, a, params));
    doc.extras[QStringLiteral("flowMode")] = 1;
    addEdge(doc, a, 0, b, 0);
    const QJsonObject json = toJson(doc);
    QString error;
    const GraphDocument restored = fromJson(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(restored.nodes.size(), doc.nodes.size());
    QCOMPARE(restored.edges.size(), doc.edges.size());
    QCOMPARE(restored.flowName, doc.flowName);
    QCOMPARE(restored.nodes[0].uid, a);
    QCOMPARE(restored.nodes[0].moduleId, 3);
    QCOMPARE(restored.nodes[0].params.value(QStringLiteral("expr")).toString(),
             QStringLiteral("{3.count}"));
    QCOMPARE(restored.extras.value(QStringLiteral("flowMode")).toInt(), 1);
    QCOMPARE(moduleIdForUid(restored, b), 4);
}

void GraphDocumentTest::w1LegacyFixtureMigration()
{
    const QString path = QFINDTESTDATA("fixtures/w1/project.vfp");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    const auto scene = root.value(QStringLiteral("scenes")).toArray().at(0).toObject();
    QString error;
    const GraphDocument doc = fromLegacySceneJson(scene, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(doc.nodes.size(), 4);
    QCOMPARE(doc.edges.size(), 3);
    QCOMPARE(doc.nodes[0].moduleId, 1);
    QCOMPARE(doc.nodes[3].moduleId, 4);
    QVERIFY(isValid(doc));
    const auto legacy = toLegacySceneJson(doc);
    QCOMPARE(legacy.value(QStringLiteral("nodes")).toArray().size(), 4);
    const auto e0 = legacy.value(QStringLiteral("connections")).toArray().at(0).toObject();
    QCOMPARE(e0.value(QStringLiteral("sourceNode")).toInt(), 0);
    QCOMPARE(e0.value(QStringLiteral("targetNode")).toInt(), 1);
    QVERIFY(!e0.value(QStringLiteral("uid")).toString().isEmpty());
    QVERIFY(!e0.value(QStringLiteral("sourceUid")).toString().isEmpty());
    QCOMPARE(legacy.value(QStringLiteral("nodes")).toArray().at(0).toObject()
                 .value(QStringLiteral("moduleId")).toInt(), 1);
    QString reloadError;
    const GraphDocument reloaded = fromLegacySceneJson(legacy, &reloadError);
    QVERIFY2(reloadError.isEmpty(), qPrintable(reloadError));
    QCOMPARE(reloaded.nodes[0].uid, doc.nodes[0].uid);
    QCOMPARE(reloaded.edges[0].uid, doc.edges[0].uid);
    QCOMPARE(reloaded.edges[0].from, doc.edges[0].from);
}

void GraphDocumentTest::duplicateIdsAreReported()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("OpencvBlobNode"), 1, QStringLiteral("Blob"));
    addNode(doc, QStringLiteral("ClassifyNode"), 2, QStringLiteral("分类"));
    doc.nodes[1].uid = a;                 // 重复 uid + 保持不同 moduleId
    auto issues = validate(doc);
    auto has = [&issues](IssueCode code) {
        for (const auto &i : issues) if (i.code == code) return true;
        return false;
    };
    QVERIFY(has(IssueCode::DuplicateNodeUid));
    doc.nodes[1].uid = makeNodeUid();
    doc.nodes[1].moduleId = 1;            // 重复模块号
    issues = validate(doc);
    QVERIFY(has(IssueCode::DuplicateModuleId));
}

void GraphDocumentTest::danglingEdge()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("OpencvBlobNode"), 1, QStringLiteral("Blob"));
    GraphEdge e;
    e.uid = makeEdgeUid();
    e.from = a;
    e.to = makeNodeUid();
    doc.edges.append(e);
    bool found = false;
    for (const auto &i : validate(doc))
        if (i.code == IssueCode::DanglingEdge) found = true;
    QVERIFY(found);
}

void GraphDocumentTest::missingTypeId()
{
    GraphDocument doc;
    addNode(doc, QString(), 1, QStringLiteral("无名"));
    bool missing = false;
    for (const auto &i : validate(doc))
        if (i.code == IssueCode::MissingTypeId) missing = true;
    QVERIFY(missing);
    ValidateConfig cfg;
    cfg.isKnownTypeId = [](const QString &id) { return id == QStringLiteral("Known"); };
    GraphDocument other;
    addNode(other, QStringLiteral("UnknownNode"), 1, QStringLiteral("未知"));
    bool unknown = false;
    for (const auto &i : validate(other, cfg))
        if (i.code == IssueCode::UnknownTypeId) unknown = true;
    QVERIFY(unknown);
}

void GraphDocumentTest::cycleRejected()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto b = addNode(doc, QStringLiteral("B"), 2, QStringLiteral("B"));
    addEdge(doc, a, 0, b, 0);
    addEdge(doc, b, 0, a, 0);
    bool cycle = false;
    for (const auto &i : validate(doc))
        if (i.code == IssueCode::InvalidCycle) cycle = true;
    QVERIFY(cycle);
    ValidateConfig cfg;
    cfg.allowCycle = true;
    QVERIFY(isValid(doc, cfg));
}

void GraphDocumentTest::portBounds()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto b = addNode(doc, QStringLiteral("B"), 2, QStringLiteral("B"));
    addEdge(doc, a, -1, b, 0);
    bool bad = false;
    for (const auto &i : validate(doc))
        if (i.code == IssueCode::InvalidPortIndex) bad = true;
    QVERIFY(bad);
    ValidateConfig cfg;
    cfg.portCount = [](const NodeUid &, bool) { return 1; };
    GraphDocument other;
    const auto x = addNode(other, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto y = addNode(other, QStringLiteral("B"), 2, QStringLiteral("B"));
    addEdge(other, x, 2, y, 0);
    bool outOfRange = false;
    for (const auto &i : validate(other, cfg))
        if (i.code == IssueCode::InvalidPortIndex) outOfRange = true;
    QVERIFY(outOfRange);
}

void GraphDocumentTest::duplicateTopologyAndBindings()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto b = addNode(doc, QStringLiteral("B"), 2, QStringLiteral("B"));
    addEdge(doc, a, 0, b, 0);
    addEdge(doc, a, 0, b, 0);
    bool duplicateEdge = false;
    for (const auto &issue : validate(doc))
        duplicateEdge |= issue.code == IssueCode::DuplicateEdge;
    QVERIFY(duplicateEdge);

    GraphDocument bindingDoc;
    const auto source = addNode(bindingDoc, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto target = addNode(bindingDoc, QStringLiteral("B"), 2, QStringLiteral("B"));
    QJsonObject binding{{QStringLiteral("slot"), 1},
                        {QStringLiteral("sourceModuleId"), 1},
                        {QStringLiteral("sourcePort"), 0}};
    QJsonObject otherBinding = binding;
    otherBinding.insert(QStringLiteral("slot"), 2);
    node(bindingDoc, target)->inputBindings = QJsonArray{binding, otherBinding};
    bool validBindings = true;
    for (const auto &issue : validate(bindingDoc))
        validBindings &= issue.code != IssueCode::InvalidBinding;
    QVERIFY(validBindings);

    otherBinding.insert(QStringLiteral("slot"), 1);   // 同槽重复订阅必须拒绝
    node(bindingDoc, target)->inputBindings = QJsonArray{binding, otherBinding};
    bool duplicateBinding = false;
    for (const auto &issue : validate(bindingDoc))
        duplicateBinding |= issue.code == IssueCode::InvalidBinding;
    QVERIFY(duplicateBinding);
    QVERIFY(uidForModuleId(bindingDoc, 1) == source);
}

void GraphDocumentTest::digestStableAcrossLegacyHashOrder()
{
    // QHash 的迭代序由进程级随机 seed 决定：同一进程内重复序列化永远得到同一顺序，
    // 无法暴露“toJson 忘了排序 legacyUids”的缺陷。这里用固定 UID 手工构造文档并钉住
    // golden 摘要：若排序被移除，换一个进程（不同 seed）跑本测试大概率给出不同摘要而判红。
    // 2026-12-25：节点卡片默认尺寸 120×80 → 188×80（GraphNode::size 默认值），toJson 会写出 size，
    // 摘要随之变化；此处按新默认值重钉，排序缺陷的判红能力不变。
    GraphDocument doc;
    for (int moduleId = 1; moduleId <= 20; ++moduleId) {
        GraphNode n;
        n.uid = QStringLiteral("node-%1").arg(moduleId, 2, 10, QLatin1Char('0'));
        n.typeId = QStringLiteral("A");
        n.moduleId = moduleId;
        n.name = QString::number(moduleId);
        doc.nodes.append(n);
        doc.legacyModuleIds.insert(n.uid, moduleId);
    }
    const QByteArray digest = QCryptographicHash::hash(
        QJsonDocument(toJson(doc)).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
    QCOMPARE(digest, QByteArrayLiteral("5ce0ee5a40ff0adae6ec574e7bd43cef8d068716b8f5f9958f3bab3eb742153c"));
}

void GraphDocumentTest::badVersionRejected()
{
    QJsonObject root;
    root[QStringLiteral("graphVersion")] = 9999;
    QString error;
    const GraphDocument doc = fromJson(root, &error);
    QVERIFY(!error.isEmpty());
    QVERIFY(doc.nodes.isEmpty());
}

void GraphDocumentTest::legacyIdMapping()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 7, QStringLiteral("A"));
    QCOMPARE(uidForModuleId(doc, 7), a);
    QCOMPARE(moduleIdForUid(doc, a), 7);
    doc.legacyModuleIds.insert(makeNodeUid(), 9);
    QCOMPARE(legacyToCurrentModuleIds(doc).value(7), 7);
    removeNode(doc, a);
    // 映射表不随编辑删除而抹掉：旧引用 {7.x} 仍能定位到历史 uid（迁移由 OP-012 决定）
    QCOMPARE(moduleIdForUid(doc, a), 7);
    QVERIFY(!node(doc, a));
}

void GraphDocumentTest::legacyReferenceMigration()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 101, QStringLiteral("A"));
    const auto b = addNode(doc, QStringLiteral("B"), 202, QStringLiteral("B"));
    doc.legacyModuleIds[a] = 1;
    doc.legacyModuleIds[b] = 2;
    node(doc, a)->params.insert(QStringLiteral("expression"),
                                QStringLiteral("x={1.value}+{2.value}+{77.value}+{global.count}"));
    node(doc, a)->params.insert(QStringLiteral("nested"),
                                QJsonArray{QStringLiteral("{2.other}")});
    node(doc, b)->inputBindings = QJsonArray{
        QJsonObject{{QStringLiteral("slot"), 4},
                    {QStringLiteral("sourceModuleId"), 1},
                    {QStringLiteral("sourcePort"), 0}}
    };
    doc.extras.insert(QStringLiteral("nodeGroups"), QJsonArray{
        QJsonObject{{QStringLiteral("title"), QStringLiteral("G")},
                    {QStringLiteral("members"), QJsonArray{1, 2}}}
    });
    doc.extras.insert(QStringLiteral("subFlows"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("S")},
                    {QStringLiteral("members"), QJsonArray{1, 2}},
                    {QStringLiteral("input"), 1},
                    {QStringLiteral("output"), 2}}
    });

    const QJsonObject scene = toLegacySceneJson(doc);
    const auto nodes = scene.value(QStringLiteral("nodes")).toArray();
    const auto remappedA = nodes.at(0).toObject();
    const auto remappedB = nodes.at(1).toObject();
    QCOMPARE(remappedA.value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("expression")).toString(),
             QStringLiteral("x={101.value}+{202.value}+{77.value}+{global.count}"));
    QCOMPARE(remappedA.value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("nested")).toArray().at(0).toString(),
             QStringLiteral("{202.other}"));
    QCOMPARE(remappedB.value(QStringLiteral("inputBindings")).toArray().at(0).toObject()
                 .value(QStringLiteral("sourceModuleId")).toInt(), 101);
    QCOMPARE(scene.value(QStringLiteral("nodeGroups")).toArray().at(0).toObject()
                 .value(QStringLiteral("members")).toArray(), QJsonArray({101, 202}));
    const auto subFlow = scene.value(QStringLiteral("subFlows")).toArray().at(0).toObject();
    QCOMPARE(subFlow.value(QStringLiteral("members")).toArray(), QJsonArray({101, 202}));
    QCOMPARE(subFlow.value(QStringLiteral("input")).toInt(), 101);
    QCOMPARE(subFlow.value(QStringLiteral("output")).toInt(), 202);
}

void GraphDocumentTest::ambiguousLegacyIdIsNotRemapped()
{
    GraphDocument doc;
    const auto first = addNode(doc, QStringLiteral("A"), 101, QStringLiteral("A"));
    const auto second = addNode(doc, QStringLiteral("B"), 202, QStringLiteral("B"));
    doc.legacyModuleIds[first] = 1;
    doc.legacyModuleIds[second] = 1;
    QVERIFY(!legacyToCurrentModuleIds(doc).contains(1));
    QCOMPARE(remapModuleReferenceText(QStringLiteral("{1.value}"),
                                      legacyToCurrentModuleIds(doc)),
             QStringLiteral("{1.value}"));
}

void GraphDocumentTest::referenceTextCompat()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 7, QStringLiteral("A"));
    const QString uidRef = QStringLiteral("{%1.result}").arg(a);
    QCOMPARE(normalizeRefText(uidRef, doc), QStringLiteral("{7.result}"));
    QCOMPARE(normalizeRefText(QStringLiteral("7.result"), doc), QStringLiteral("7.result"));
    QCOMPARE(normalizeRefText(QStringLiteral("global.count"), doc), QStringLiteral("global.count"));
    QCOMPARE(normalizeRefText(QStringLiteral("round.sequence"), doc), QStringLiteral("round.sequence"));
    QCOMPARE(denormalizeRefText(uidRef, doc), uidRef);
}

void GraphDocumentTest::removeNodeDropsEdges()
{
    GraphDocument doc;
    const auto a = addNode(doc, QStringLiteral("A"), 1, QStringLiteral("A"));
    const auto b = addNode(doc, QStringLiteral("B"), 2, QStringLiteral("B"));
    const auto e = addEdge(doc, a, 0, b, 0);
    QVERIFY(removeNode(doc, a));
    QVERIFY(!node(doc, a));
    QVERIFY(!edge(doc, e));
    QVERIFY(node(doc, b));
    QVERIFY(!removeEdge(doc, makeEdgeUid()));
}

void GraphDocumentTest::legacySceneRejectsAmbiguousIds()
{
    const QJsonObject connection{{QStringLiteral("sourceNode"), -1},
                                 {QStringLiteral("targetNode"), 0}};
    QJsonObject missingIdNode{{QStringLiteral("moduleId"), 1}};
    QJsonObject otherNode{{QStringLiteral("id"), 0},
                          {QStringLiteral("moduleId"), 2}};
    QJsonObject scene{{QStringLiteral("nodes"), QJsonArray{missingIdNode, otherNode}},
                      {QStringLiteral("connections"), QJsonArray{connection}}};
    QString error;
    GraphDocument doc = fromLegacySceneJson(scene, &error);
    QVERIFY(doc.nodes.isEmpty());
    QVERIFY(doc.edges.isEmpty());
    QVERIFY(error.contains(QStringLiteral("缺少有效的文件内编号")));

    QJsonObject duplicateNode{{QStringLiteral("id"), 0},
                              {QStringLiteral("moduleId"), 3}};
    scene[QStringLiteral("nodes")] = QJsonArray{otherNode, duplicateNode};
    error.clear();
    doc = fromLegacySceneJson(scene, &error);
    QVERIFY(doc.nodes.isEmpty());
    QVERIFY(doc.edges.isEmpty());
    QVERIFY(error.contains(QStringLiteral("编号重复")));

    scene[QStringLiteral("nodes")] = QJsonArray{otherNode};
    scene[QStringLiteral("connections")] = QJsonArray{connection};
    error.clear();
    doc = fromLegacySceneJson(scene, &error);
    QVERIFY(doc.nodes.isEmpty());
    QVERIFY(doc.edges.isEmpty());
    QVERIFY(error.contains(QStringLiteral("旧节点编号")));
}

void GraphDocumentTest::emptyProjectFixture()
{
    const QString path = QFINDTESTDATA("fixtures/project/transaction-v1.json");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    const auto scene = root.value(QStringLiteral("baseline")).toObject();
    const auto nodes = scene.value(QStringLiteral("scenes")).toArray();
    QVERIFY(!nodes.isEmpty());
    QString error;
    const GraphDocument doc = fromLegacySceneJson(nodes.at(0).toObject(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(doc.nodes.isEmpty());
    QVERIFY(doc.edges.isEmpty());
}

QTEST_GUILESS_MAIN(GraphDocumentTest)
#include "graph_document_test.moc"
