// WS-06：图片路径写入轮次记录，可从记录打开图片（DB 往返 / 旧库升级 / JSONL 兜底 / 真实流程轮末记录）。
#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QUuid>

#include "AppDatabase.h"
#include "DataObject.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "FlowScene.h"
#include "HalconNode.h"
#include "InspectionRecord.h"
#include "InspectionSpill.h"
#include "OpencvUtil.h"
#include "OutputImageNode.h"

namespace {

InspectionRecord makeRecord(const QString &flow, const QString &node, const QString &runId,
                            quint64 roundId, const QString &imagePath)
{
    InspectionRecord r;
    r.flowName = flow;
    r.nodeName = node;
    r.passed = true;
    r.value = QStringLiteral("OK");
    r.runId = runId;
    r.roundId = roundId;
    r.recordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    r.imagePath = imagePath;
    return r;
}

class TestImageSourceNode final : public HalconNode
{
public:
    TestImageSourceNode() = default;
    void init() override { addOutputPort(QStringLiteral("图像"), PortDataType::Image); }
    bool process() override { return processDataOutputs(); }
    void run(bool = true) override
    {
        m_params[QStringLiteral("moduleStatus")] = true;
        m_outputImage = OpencvUtil::matToImage(cv::Mat(8, 6, CV_8UC3, cv::Scalar(12, 34, 56)));
    }
};

class MemoryRoundSink final : public vfp::ports::IRoundInspectionSink
{
public:
    bool flushRoundRecords(const vfp::domain::RoundResult &, const QString &,
                           const QList<InspectionRecord> &records, QString *) override
    {
        batches.append(records);
        return true;
    }
    QList<QList<InspectionRecord>> batches;
};

} // namespace

class InspectionImagePathTest : public QObject
{
    Q_OBJECT

private slots:
    void dbRoundTripPersistsImagePath();
    void oldDatabaseUpgradeKeepsRowsAndAddsColumn();
    void jsonlSpillRoundTripKeepsImagePath();
    void parseRejectsNonStringImagePath();
    void flowRoundRecordCarriesSavedImagePath();
};

void InspectionImagePathTest::dbRoundTripPersistsImagePath()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("images.db"))),
             qPrintable(db->lastDatabaseError()));

    const QString runId = QStringLiteral("run-ws06");
    const QString imagePath = tmp.filePath(QStringLiteral("snap_001.png"));
    InspectionRecord withImage = makeRecord(QStringLiteral("流程A"), QStringLiteral("输出图像 [2]"),
                                            runId, 1, imagePath);
    InspectionRecord withoutImage = makeRecord(QStringLiteral("流程A"), QStringLiteral("计数 [1]"),
                                               runId, 1, QString());
    QVERIFY2(db->saveInspectionResults({withImage, withoutImage}), qPrintable(db->lastDatabaseError()));

    const QDateTime from = QDateTime::currentDateTime().addDays(-1);
    const QDateTime to = QDateTime::currentDateTime().addDays(1);
    const QList<InspectionRecord> rows = db->queryResults(from, to, 100);
    QCOMPARE(rows.size(), 2);
    bool foundImage = false;
    bool foundPlain = false;
    for (const InspectionRecord &r : rows) {
        if (r.nodeName == withImage.nodeName) {
            QCOMPARE(r.imagePath, imagePath);
            foundImage = true;
        } else if (r.nodeName == withoutImage.nodeName) {
            QVERIFY(r.imagePath.isEmpty());
            foundPlain = true;
        }
    }
    QVERIFY(foundImage && foundPlain);

    const QList<InspectionRecord> roundRows = db->queryRoundResults(runId, 1);
    QCOMPARE(roundRows.size(), 2);
    bool roundFoundImage = false;
    for (const InspectionRecord &r : roundRows) {
        if (r.nodeName == withImage.nodeName) {
            QCOMPARE(r.imagePath, imagePath);
            roundFoundImage = true;
        }
    }
    QVERIFY(roundFoundImage);

    QList<InspectionRecord> pageRows;
    int total = 0;
    QVERIFY(db->queryRoundResultsPage(runId, 1, 10, &pageRows, &total));
    QCOMPARE(total, 2);
    QCOMPARE(pageRows.size(), 2);
    bool pageFoundImage = false;
    for (const InspectionRecord &r : pageRows) {
        if (r.nodeName == withImage.nodeName) {
            QCOMPARE(r.imagePath, imagePath);
            pageFoundImage = true;
        }
    }
    QVERIFY(pageFoundImage);
}

void InspectionImagePathTest::oldDatabaseUpgradeKeepsRowsAndAddsColumn()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString legacyPath = tmp.filePath(QStringLiteral("legacy.db"));
    const QString connectionName = QStringLiteral("ws06_legacy_fixture");
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        probe.setDatabaseName(legacyPath);
        QVERIFY(probe.open());
        QSqlQuery query(probe);
        QVERIFY2(query.exec(QStringLiteral(
                     "CREATE TABLE inspection_results ("
                     "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                     "flow_name TEXT NOT NULL, node_name TEXT NOT NULL,"
                     "passed INTEGER NOT NULL, value TEXT,"
                     "timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,"
                     "run_id TEXT, round_id INTEGER, record_id TEXT)")),
                 qPrintable(query.lastError().text()));
        QVERIFY2(query.exec(QStringLiteral(
                     "INSERT INTO inspection_results (flow_name, node_name, passed, value, run_id, round_id, record_id) "
                     "VALUES ('旧流程', '旧节点', 0, 'NG', 'legacy-run', 3, 'legacy-record')")),
                 qPrintable(query.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(connectionName);

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(legacyPath), qPrintable(db->lastDatabaseError()));

    // 旧行保留且 image_path 为空（NULL 读成空串，不伪造路径）
    const QList<InspectionRecord> oldRows = db->queryRoundResults(QStringLiteral("legacy-run"), 3);
    QCOMPARE(oldRows.size(), 1);
    QCOMPARE(oldRows.first().nodeName, QStringLiteral("旧节点"));
    QVERIFY(oldRows.first().imagePath.isEmpty());

    // 升级后可写入带图片路径的新记录
    const QString imagePath = tmp.filePath(QStringLiteral("new.png"));
    InspectionRecord fresh = makeRecord(QStringLiteral("新流程"), QStringLiteral("输出图像 [2]"),
                                        QStringLiteral("new-run"), 1, imagePath);
    QVERIFY2(db->saveInspectionResults({fresh}), qPrintable(db->lastDatabaseError()));
    const QList<InspectionRecord> newRows = db->queryRoundResults(QStringLiteral("new-run"), 1);
    QCOMPARE(newRows.size(), 1);
    QCOMPARE(newRows.first().imagePath, imagePath);
}

void InspectionImagePathTest::jsonlSpillRoundTripKeepsImagePath()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("spill.db"));
    const QString imagePath = tmp.filePath(QStringLiteral("产品甲/不良_001.png"));
    const InspectionRecord record = makeRecord(QStringLiteral("流程A"), QStringLiteral("输出图像 [2]"),
                                               QStringLiteral("run-spill"), 2, imagePath);
    QString writtenPath;
    QString error;
    QVERIFY2(InspectionSpill::writeBatch(dbPath, {record}, &writtenPath, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(writtenPath));
    {
        QFile f(writtenPath);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QByteArray line = f.readLine();
        QVERIFY2(line.contains("\"imagePath\""), line.constData());
        InspectionRecord parsed;
        QString parseError;
        QVERIFY2(parseInspectionReplayLine(line.trimmed(), &parsed, &parseError), qPrintable(parseError));
        QCOMPARE(parsed.imagePath, imagePath);
    }

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("replay.db"))),
             qPrintable(db->lastDatabaseError()));
    int imported = 0;
    int rejected = 0;
    QString firstError;
    QVERIFY2(db->replayInspectionJsonl(writtenPath, &imported, &rejected, &firstError),
             qPrintable(firstError));
    QCOMPARE(imported, 1);
    QCOMPARE(rejected, 0);
    const QList<InspectionRecord> rows = db->queryRoundResults(QStringLiteral("run-spill"), 2);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().imagePath, imagePath);
}

void InspectionImagePathTest::parseRejectsNonStringImagePath()
{
    InspectionRecord out;
    QString error;
    const QByteArray bad = QByteArrayLiteral(
        "{\"flow\":\"f\",\"node\":\"n\",\"passed\":true,\"value\":\"OK\",\"imagePath\":123}");
    QVERIFY(!parseInspectionReplayLine(bad, &out, &error));
    QVERIFY(error.contains(QStringLiteral("imagePath")));

    // 缺 imagePath 的旧行合法（保持空串）
    const QByteArray legacy = QByteArrayLiteral(
        "{\"flow\":\"f\",\"node\":\"n\",\"passed\":true,\"value\":\"OK\"}");
    QVERIFY(parseInspectionReplayLine(legacy, &out, &error));
    QVERIFY(out.imagePath.isEmpty());
}

void InspectionImagePathTest::flowRoundRecordCarriesSavedImagePath()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("flow.db"))),
             qPrintable(db->lastDatabaseError()));

    FlowScene scene;
    auto *source = new TestImageSourceNode;
    source->setModuleId(1);
    source->setName(QStringLiteral("图像源"));
    source->init();
    scene.adoptNode(source, QPointF(0, 0));

    auto *output = new OutputImageNode;
    output->setModuleId(2);
    output->setName(QStringLiteral("输出图像"));
    output->init();
    output->setParam(QStringLiteral("saveDir"), tmp.path());
    output->setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    output->setParam(QStringLiteral("format"), 0);
    output->setParam(QStringLiteral("overwrite"), false);
    output->setParam(QStringLiteral("syncSave"), true);
    scene.adoptNode(output, QPointF(200, 0));
    QVERIFY2(scene.createConnection(source->outputPorts().first(), output->inputPorts().first(), true),
             "无法连接图像源与输出图像节点");

    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("图片路径流程"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);

    QVERIFY(!sink.batches.isEmpty());
    const QList<InspectionRecord> records = sink.batches.last();
    QString savedPath;
    bool sourceHasNoImage = false;
    for (const InspectionRecord &r : records) {
        if (r.nodeName.contains(QStringLiteral("输出图像"))) {
            savedPath = r.imagePath;
        } else if (r.nodeName.contains(QStringLiteral("图像源"))) {
            sourceHasNoImage = r.imagePath.isEmpty();
        }
    }
    QVERIFY2(!savedPath.isEmpty(), "输出图像节点的轮次记录必须带图片路径");
    QVERIFY2(QFileInfo::exists(savedPath), qPrintable(savedPath));
    QVERIFY2(QFileInfo(savedPath).fileName().startsWith(QStringLiteral("snap")),
             qPrintable(savedPath));
    QVERIFY2(sourceHasNoImage, "非存图节点的记录不得带图片路径");

    ex->setFlowScene(nullptr);
}

QTEST_MAIN(InspectionImagePathTest)
#include "inspection_image_path_test.moc"
