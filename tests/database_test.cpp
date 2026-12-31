// 数据库跨线程访问测试
//
// 背景：QSqlDatabase 具有线程亲和性 —— 一个连接只能在创建它的线程使用。
// 本工程在 main() 中于主线程 initialize()，但检测流程（FlowExecutor 工作线程）
// 会调用 saveInspectionResult / addAlarm / logOperation 写库。
// 若沿用单条共享连接，Qt 会打印
//   "QSqlDatabasePrivate::database: requested database does not belong to the calling thread."
// 并且写入静默失败，极端情况下崩溃。
//
// 本测试用「工作线程写库 + 多线程并发写库」覆盖该路径：
//   · 旧实现：writeOk == false（QSqlQuery 在非归属线程上 exec 失败）
//   · 新实现：每线程独立连接（同一 SQLite 文件 + WAL），writeOk == true
//
// 另加一条 P1 腿（testZeroRowWritesAreFailures）：UPDATE/DELETE 影响 0 行不是成功，
// 且写库函数凡返回 false 都必须留下一条能显示给现场的原因文本（op/stage/open/db/driver）。
#include <QtTest/QtTest>
#include <QObject>
#include <QThread>
#include <QTemporaryDir>
#include <QDateTime>
#include <QElapsedTimer>
#include <QList>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>   // lastError().text()：只含前两个头时 QSqlError 只有前向声明
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QCryptographicHash>
#include <QScopeGuard>
#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QMessageBox>
#include <QInputDialog>

#include "AppDatabase.h"
#include "UserManagementDialog.h"
#include "SessionManager.h"
#include <atomic>
#include <thread>
#include "SchemeCrypto.h"
#include "RecordNode.h"
#include "RoundSummaryRecord.h"
#include "DataObject.h"

/// 模拟 FlowExecutor 工作线程执行一次检测结果落库
class DbWorkerThread : public QThread
{
public:
    bool writeOk = false;
    bool readOk = false;
    int visibleRows = -1;

    void run() override
    {
        AppDatabase *db = AppDatabase::instance();

        writeOk = db->saveInspectionResult(QStringLiteral("workerFlow"),
                                           QStringLiteral("workerNode"),
                                           true,
                                           QStringLiteral("42.5"));

        // 用宽窗口查询，避免时区/格式造成的边界抖动
        const QList<InspectionRecord> rows =
            db->queryResults(QDateTime::currentDateTime().addYears(-1),
                             QDateTime::currentDateTime().addDays(1),
                             200);
        visibleRows = rows.size();
        readOk = true;

        db->logOperation(QStringLiteral("worker"),
                         QStringLiteral("dbThreadTest"),
                         QStringLiteral("write from worker thread"));
    }
};

/// 模拟多个流程同时落库
class ConcurrentWriterThread : public QThread
{
public:
    QString tag;
    int iterations = 0;
    int succeeded = 0;

    void run() override
    {
        AppDatabase *db = AppDatabase::instance();
        for (int i = 0; i < iterations; ++i) {
            if (db->saveInspectionResult(tag,
                                         QStringLiteral("node%1").arg(i),
                                         (i % 2) == 0,
                                         QString::number(i)))
                ++succeeded;
        }
    }
};

class DatabaseTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void testMainThreadWriteRead();
    void testWorkerThreadWriteRead();
    void testConcurrentWriters();
    void testPasswordHashRoundTrip();
    void testBatchInspectionResults();
    // OP-022：JSONL 重放行的身份校验必须与 DB 写侧同一套口径
    void testReplayLineIdentityGate();
    void testCommittedUnknownBatchCanRecoverThroughIdempotentReplay();
    void testRoundIdentityPersistsAndSeparatesRounds();
    void testLegacyResultsSchemaMigratesWithoutRewritingHistory();
    void testDuplicateRecordIdMigrationFailsClosed();
    void testThreadConnectionFollowsDatabasePath();
    void testZeroRowWritesAreFailures();
    // U-97：读族六处 prepare/exec 返回值原先整份丢掉，读失败返回空表而无声。
    // 必须排在 testWriteFailureIsVisibleAndNotMisleading 之前——那一腿要 DROP
    // inspection_results，本腿 DROP users 之后要把它建回来，两张表互不相干。
    void testReadFailureIsAlsoVisible();
    // 第九轮复核 P1-1/P1-2/P1-3：读侧的三态判定与 exec 留痕。
    // 排在 testReadFailureIsAlsoVisible 之后、testWriteFailureIsVisibleAndNotMisleading 之前：
    // 这三条只动 users 表，自己造夹具也自己建回来，与 inspection_results 那条互不相干。
    void testAdminPasswordStateIsThreeValued();
    void testAccountSurfaceSeparatesEmptyFromUnreadable();
    void testReadFailureIsNotMistakenForWrongPassword();
    // 账户口令 KDF 的旧格式走通腿：无盐 SHA-256（最早的形态）与「盐hex:摘要hex」（2026-10
    // 之前的加盐自制迭代链）都要能登进来，且登录成功那一刻被换写成 PBKDF2 token。
    // 只动 users 表、自己造夹具也自己收，排在最后一腿（DROP inspection_results 那条）之前。
    void testLegacyHashesAuthenticateAndUpgrade();
    // P2-1（2026-10-30）：轮数抬到 210000 之后，老 PBKDF2 token 要能在登录时被换写
    void testLowIterationTokenIsUpgradedOnLogin();
    // 时间戳口径三腿（2026-10-25 复核 P1）：库里是 UTC 墙钟，查询绑定/读回/purge 曾按本地口径，
    // 同一天的行全落在 BETWEEN 之外（凌晨查报表=0 行）、界面整体慢一个时区偏移。
    // 旧测试的下界是 addYears(-1)，永远大于库里的日期，绕过了"同一天"边界——所以这里用当天窗口。
    void testSameDayWindowFindsJustWrittenRow();
    void testOperationLogUserFilterPushedDown();
    void testReadBackTimestampMatchesInsertInstant();
    // OP-022：轮末汇总行的 finishedAt 必须落库（不是 SQLite 写入瞬间）
    void testRoundSummaryTimestampPersists();
    void testPurgeKeepsRowsInsideRetentionWindow();
    // ⚠️ 必须排在最后：本腿会 DROP 掉 inspection_results 来复现"表不在"的写失败路径
    void testWriteFailureIsVisibleAndNotMisleading();

    // r19 P1-2：拆锁后读者写者要能真并发（写不被饿死、读不读到半事务）
    void concurrentReadDoesNotBlockWriter();

    // r19 P2：feature_samples 原先不在保留清理的表里，BLOB 只涨不消
    void purgeAlsoCoversFeatureSamples();
    void purgeCoversAllFourTables();
    void purgeReportsIncompleteWhenOneTableFails();
    void testFailedInitializeIsFailClosedAndRecoverable();
    void testCommittedDataSurvivesWalSnapshotWithoutCleanClose();
    void testClearAlarmsRespectsWriteGateAndRole();
    void testUserManagementDialogReadOnlyState();

private:
    QTemporaryDir m_tempDir;
};

void DatabaseTest::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "无法创建临时目录");
    // 指向临时库文件，避免污染真实 data/visionflow.db
    QVERIFY2(AppDatabase::instance()->initialize(m_tempDir.filePath(QStringLiteral("test.db"))),
             "数据库初始化失败");
}

namespace {
/// users 表的 DDL：与 AppDatabase::createTables 里那一份逐字节同一句。
/// 三条新腿都要「把表建回来」，抄三份就会走偏，所以留一处。
const QString kUsersDdl = QStringLiteral(
    "CREATE TABLE users ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT UNIQUE NOT NULL,"
    "  password_hash TEXT NOT NULL,"
    "  role TEXT NOT NULL DEFAULT 'Operator',"
    "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP)");

/// 在探针连接上跑一条语句：成功回空串，失败回驱动原文（当断言消息用）。
QString probeExec(QSqlDatabase &probe, const QString &sql)
{
    QSqlQuery q(probe);
    if (q.exec(sql)) {
        return QString();
    }
    return q.lastError().text();
}
}

void DatabaseTest::testMainThreadWriteRead()
{
    AppDatabase *db = AppDatabase::instance();
    QVERIFY(db->saveInspectionResult(QStringLiteral("mainFlow"),
                                     QStringLiteral("mainNode"),
                                     false,
                                     QStringLiteral("7.5")));

    const QList<InspectionRecord> rows =
        db->queryResults(QDateTime::currentDateTime().addYears(-1),
                         QDateTime::currentDateTime().addDays(1),
                         500);
    QVERIFY2(rows.size() >= 1, "主线程写入后应能查到记录");
}

// ---- 时间戳口径（2026-10-25 复核 P1）----

void DatabaseTest::testSameDayWindowFindsJustWrittenRow()
{
    AppDatabase *db = AppDatabase::instance();
    const QString flow = QStringLiteral("tzFlow");
    const QString node = QStringLiteral("tzNode");
    QVERIFY2(db->saveInspectionResult(flow, node, true, QStringLiteral("1")),
             "写入失败，本腿前提不成立");

    const QDateTime now = QDateTime::currentDateTime();

    // ① 「最近 24 小时」——默认区间，也是故障表现最直接的地方：绑定值曾带 'T' 分隔，
    //    与库里的 ' ' 分隔串比 BETWEEN 时同一天的行全被排除（凌晨查出来就是 0 行）。
    const QList<InspectionRecord> last24 =
        db->queryResults(now.addDays(-1), now, 500);
    bool found24 = false;
    for (const InspectionRecord &r : last24)
        if (r.flowName == flow && r.nodeName == node)
            found24 = true;
    QVERIFY2(found24, "刚写入的记录在「最近 24 小时」窗口里查不到：时间戳口径不一致（UTC/本地打架）");

    // ② 跨午夜的日历日窗口：今天 00:00 到现在
    const QDateTime dayStart(now.date(), QTime(0, 0, 0));
    const QList<InspectionRecord> today = db->queryResults(dayStart, now, 500);
    bool foundToday = false;
    for (const InspectionRecord &r : today)
        if (r.flowName == flow && r.nodeName == node)
            foundToday = true;
    QVERIFY2(foundToday, "刚写入的记录在「今天 00:00 起」窗口里查不到：日历日边界口径不一致");
}

void DatabaseTest::testReadBackTimestampMatchesInsertInstant()
{
    AppDatabase *db = AppDatabase::instance();
    QVERIFY2(db->saveInspectionResult(QStringLiteral("tzReadFlow"),
                                      QStringLiteral("tzReadNode"),
                                      true,
                                      QStringLiteral("2")),
             "写入失败，本腿前提不成立");

    const QDateTime before = QDateTime::currentDateTime();
    const QList<InspectionRecord> rows =
        db->queryResults(before.addSecs(-60), QDateTime::currentDateTime().addSecs(60), 50);
    QVERIFY2(!rows.isEmpty(), "写完后立刻查不到本行");

    const InspectionRecord r = rows.first();
    // 读回值必须与插入时刻是同一个瞬间（无论库里存的是 UTC 墙钟、界面要本地时刻）。
    // 旧实现把 UTC 文本当本地解析 ⇒ 差一个时区偏移（东八区 = 慢 8 小时），这条会红。
    const qint64 skew = r.timestamp.secsTo(before);
    QVERIFY2(qAbs(skew) < 120,
             qPrintable(QStringLiteral("读回时间与插入时刻相差 %1 秒（时区口径错）").arg(skew)));

    // 报警与操作日志同口径（三条查询共用同一对辅助函数，各验一条）
    QVERIFY(db->addAlarm(QStringLiteral("tzModule"), QStringLiteral("Warning"),
                         QStringLiteral("tz alarm")));
    const QList<AlarmRecord> alarms =
        db->queryAlarms(before.addSecs(-60), QDateTime::currentDateTime().addSecs(60), 50);
    bool alarmOk = false;
    for (const AlarmRecord &a : alarms) {
        if (a.module == QStringLiteral("tzModule") && qAbs(a.timestamp.secsTo(before)) < 120)
            alarmOk = true;
    }
    QVERIFY2(alarmOk, "报警记录在同一天窗口查不到，或读回时间偏了一个时区");

    // logOperation 返回 void：失败与否由下面同窗口能否查到该行来判定（与另两条同一判据）
    db->logOperation(QStringLiteral("tzUser"), QStringLiteral("tzAction"),
                     QStringLiteral("tz op"));
    const QList<OperationLogRecord> ops =
        db->queryOperationLogs(before.addSecs(-60),
                               QDateTime::currentDateTime().addSecs(60), 50);
    bool opOk = false;
    for (const OperationLogRecord &o : ops) {
        if (o.action == QStringLiteral("tzAction") && qAbs(o.timestamp.secsTo(before)) < 120)
            opOk = true;
    }
    QVERIFY2(opOk, "操作日志在同一天窗口查不到，或读回时间偏了一个时区");
}

void DatabaseTest::testRoundSummaryTimestampPersists()
{
    AppDatabase *db = AppDatabase::instance();
    vfp::domain::RoundResult result;
    result.flowName = QStringLiteral("summaryTsFlow");
    result.runId = QStringLiteral("summary-ts-run");
    result.roundId = 3;
    result.finishedAt = QDateTime::currentDateTimeUtc().addSecs(-7200);  // 明确早于写入瞬间 2h
    result.passed = true;
    result.finalPassed = true;
    const InspectionRecord summary = vfp::domain::roundSummaryRecord(result);
    QVERIFY(summary.timestamp.isValid());
    QVERIFY(db->saveInspectionResults({summary}));

    const QList<InspectionRecord> rows = db->queryRoundResults(result.runId, result.roundId);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().nodeName, kRoundSummaryNodeName);
    // 读回必须≈轮末结算时刻；旧实现写 SQLite CURRENT_TIMESTAMP 会得到写入瞬间（差 ~7200s）
    const qint64 skew = rows.first().timestamp.secsTo(result.finishedAt.toLocalTime());
    QVERIFY2(qAbs(skew) <= 2,
             qPrintable(QStringLiteral("汇总行时间与轮末结算时刻相差 %1 秒（timestamp 未落库）").arg(skew)));
}

void DatabaseTest::testPurgeKeepsRowsInsideRetentionWindow()
{
    AppDatabase *db = AppDatabase::instance();

    // 用探针连接按存储口径（UTC 墙钟）直接插两行：一行在保留窗内（20 小时前），
    // 一行在窗外（40 小时前）。public API 不接受自定义时间戳，只能走探针。
    const QString kProbe = QStringLiteral("p1_probe_purge_tz");
    QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), kProbe);
    probe.setDatabaseName(db->databasePath());
    QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));

    const QString inside = QDateTime::currentDateTimeUtc().addSecs(-20 * 3600)
                               .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString outside = QDateTime::currentDateTimeUtc().addSecs(-40 * 3600)
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    auto insertAt = [&probe](const QString &ts) {
        QSqlQuery q(probe);
        return q.exec(QStringLiteral(
            "INSERT INTO inspection_results (flow_name,node_name,passed,value,timestamp) "
            "VALUES ('tzPurgeFlow','tzPurgeNode',1,'0','%1')").arg(ts));
    };
    QVERIFY2(insertAt(inside), qPrintable(probe.lastError().text()));
    QVERIFY2(insertAt(outside), qPrintable(probe.lastError().text()));
    probe.close();
    QSqlDatabase::removeDatabase(kProbe);

    // 保留 1 天：20 小时前的行必须活下来（旧实现 cutoff 用本地串，边界早一个时区偏移，
    // 会把窗内的行提前删掉）；40 小时前的行必须被删掉（证明 purge 仍然在工作，不是空转）。
    const int removed = db->purgeOldRecords(1);
    QVERIFY2(removed >= 1, qPrintable(QStringLiteral(
        "purgeOldRecords(1) 一行都没删（%1）：清理逻辑可能已失效").arg(removed)));

    const QList<InspectionRecord> rows =
        db->queryResults(QDateTime::currentDateTime().addDays(-2),
                         QDateTime::currentDateTime().addDays(1), 500);
    bool insideAlive = false;
    bool outsideGone = true;
    for (const InspectionRecord &r : rows) {
        if (r.flowName != QStringLiteral("tzPurgeFlow"))
            continue;
        // 20h/40h 用「与此刻的间隔」区分，避免再依赖任何时区口径
        const qint64 age = r.timestamp.secsTo(QDateTime::currentDateTime());
        if (qAbs(age - 20 * 3600) < 3600)
            insideAlive = true;
        if (qAbs(age - 40 * 3600) < 3600)
            outsideGone = false;
    }
    QVERIFY2(insideAlive, "保留窗内（20 小时前）的行被 purge 删掉了：cutoff 用了本地时间串");
    QVERIFY2(outsideGone, "窗外（40 小时前）的行没被删掉：purge 边界口径同样有问题");
}

// 旧实现会在工作线程上失败；这是本测试的核心断言
void DatabaseTest::testWorkerThreadWriteRead()
{
    DbWorkerThread worker;
    worker.start();
    QVERIFY2(worker.wait(10000), "工作线程未在超时内结束");

    QVERIFY2(worker.writeOk, "工作线程写库失败（连接线程亲和性未处理）");
    QVERIFY2(worker.readOk, "工作线程查询失败");
    QVERIFY2(worker.visibleRows >= 1, "工作线程写入的记录应可见");
}

void DatabaseTest::testConcurrentWriters()
{
    // 4 条流程并发落库，各写 25 条
    QList<ConcurrentWriterThread *> writers;
    for (int t = 0; t < 4; ++t) {
        auto *w = new ConcurrentWriterThread();
        w->tag = QStringLiteral("flow%1").arg(t);
        w->iterations = 25;
        writers.append(w);
    }
    for (ConcurrentWriterThread *w : writers)
        w->start();
    for (ConcurrentWriterThread *w : writers) {
        QVERIFY2(w->wait(20000), "并发写线程未在超时内结束");
        QCOMPARE(w->succeeded, w->iterations);
    }

    const QList<InspectionRecord> rows =
        AppDatabase::instance()->queryResults(QDateTime::currentDateTime().addYears(-1),
                                              QDateTime::currentDateTime().addDays(1),
                                              1000);
    QVERIFY2(rows.size() >= 100, "并发写入的记录数量不足");
}

void DatabaseTest::testPasswordHashRoundTrip()
{
    const QString hash = AppDatabase::createPasswordHash(QStringLiteral("p@ssw0rd"));
    // token 形：pbkdf2$<轮数>$<盐hex>$<摘要hex>——旧形里那个冒号分隔不再出现在新 token 中
    QVERIFY2(hash.startsWith(QStringLiteral("pbkdf2$")), qPrintable(hash));
    QVERIFY2(hash.count(QLatin1Char('$')) == 3, qPrintable(hash));
    QVERIFY(AppDatabase::verifyPassword(QStringLiteral("p@ssw0rd"), hash));
    QVERIFY(!AppDatabase::verifyPassword(QStringLiteral("wrong"), hash));

    // 每串独立盐：同口令两枚 token 不重串（定值盐的破坏形状当场红），盐 hex 占 16 字节 32 位
    const QString again = AppDatabase::createPasswordHash(QStringLiteral("p@ssw0rd"));
    QVERIFY2(hash != again, "同一口令的两枚 token 不该同串（盐位失效）");
    QCOMPARE(again.split(QLatin1Char('$')).at(2).size(), 32);

    // token 里的轮数是数据不是报价：封顶外的一概不进派生（与方案信封进口的先值检同一叙事）。
    // 钉「任何先派生的退回形状」：把上限拧掉重编，这枚腿读红（封顶外 token 全额付派生）。
    const QStringList parts = hash.split(QLatin1Char('$'));
    const QString oversized = QStringLiteral("pbkdf2$999999999$%1$%2").arg(parts[2], parts[3]);
    QElapsedTimer clock;
    clock.start();
    const bool accepted = AppDatabase::verifyPassword(QStringLiteral("p@ssw0rd"), oversized);
    const qint64 elapsed = clock.elapsed();
    QVERIFY2(!accepted, "封顶外的轮数 token 不该通过校验");
    QVERIFY2(elapsed < 700,
             qPrintable(QStringLiteral("封顶外 token 耗时 %1 ms，先值检后派生的界是 700 ms")
                            .arg(elapsed)));
}

// 一轮执行的检测结果应当整批落到**一个事务**里（连续模式下每节点一次自动提交是主要固定开销）
void DatabaseTest::testBatchInspectionResults()
{
    AppDatabase *db = AppDatabase::instance();

    // 空批：直接成功，不产生事务
    QVERIFY2(db->saveInspectionResults(QList<InspectionRecord>()), "空批应当直接成功");

    QList<InspectionRecord> batch;
    for (int i = 0; i < 30; ++i) {
        InspectionRecord r;
        r.flowName = QStringLiteral("batchFlow");
        r.nodeName = QStringLiteral("batchNode%1").arg(i);
        r.passed = (i % 3) != 0;
        r.value = QString::number(i * 1.5);
        batch.append(r);
    }
    QVERIFY2(db->saveInspectionResults(batch), "批量写入失败");

    // 用宽窗口查询避开时区/格式边界（与其它用例一致），再按流程名过滤
    const QList<InspectionRecord> rows =
        db->queryResults(QDateTime::currentDateTime().addYears(-1),
                         QDateTime::currentDateTime().addDays(1),
                         1000);
    int found = 0;
    for (const InspectionRecord &r : rows) {
        if (r.flowName == QStringLiteral("batchFlow")) {
            ++found;
        }
    }
    QCOMPARE(found, 30);
}

void DatabaseTest::testReplayLineIdentityGate()
{
    // 与 FlowExecutor::spillBatchToDisk 写出的 JSONL 同形；读侧逐行校验身份
    const QByteArray full = R"({"ts":"2026-12-08T01:02:03.456Z","flow":"f","node":"n","passed":true,"value":"42","runId":"{uuid}","roundId":7})";
    InspectionRecord r;
    QString err;
    QVERIFY2(parseInspectionReplayLine(full, &r, &err), qPrintable(err));
    QVERIFY2(hasRoundIdentity(r.runId, r.roundId), "完整身份必须识别为有效");
    QCOMPARE(r.runId, QStringLiteral("{uuid}"));
    QCOMPARE(r.roundId, quint64(7));
    QCOMPARE(r.value, QStringLiteral("42"));
    QVERIFY(r.timestamp.isValid());

    // 历史/手工行：两字段都缺，合法且保持 NULL/0
    const QByteArray legacy = R"({"ts":"2026-12-08T01:02:03.456Z","flow":"f","node":"n","passed":false,"value":"x"})";
    QVERIFY2(parseInspectionReplayLine(legacy, &r, &err), qPrintable(err));
    QVERIFY(!hasRoundIdentity(r.runId, r.roundId));
    QVERIFY(r.runId.isEmpty());
    QCOMPARE(r.roundId, quint64(0));

    // 半套身份：只缺一边，必须逐行拒绝，不能补 0/NULL
    QVERIFY(!parseInspectionReplayLine(
        R"({"flow":"f","node":"n","runId":"r1"})", &r, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!parseInspectionReplayLine(
        R"({"flow":"f","node":"n","roundId":3})", &r, &err));
    // 类型错误 / 非正 roundId 同样拒绝
    QVERIFY(!parseInspectionReplayLine(
        R"({"flow":"f","node":"n","runId":123,"roundId":3})", &r, &err));
    QVERIFY(!parseInspectionReplayLine(
        R"({"flow":"f","node":"n","runId":"r1","roundId":0})", &r, &err));
    QVERIFY(!parseInspectionReplayLine("not-json", &r, &err));
    // 与 DB 写侧共用：半套身份写库同样失败
    QVERIFY(!AppDatabase::instance()->saveInspectionResult(
        QStringLiteral("replayFlow"), QStringLiteral("half"), true,
        QStringLiteral("1"), QStringLiteral("onlyRun"), 0));

    // 完整闭环：写一份与 spillBatchToDisk 同形的 JSONL → 导入 → 用 queryRoundResults 精确取回。
    // n1/n2 之外再放一条同名 n1 的第二次执行：它代表循环/子流程的真实多行，不是重复导入。
    const QString jsonl = m_tempDir.filePath(QStringLiteral("spill-replay.jsonl"));
    QFile jf(jsonl);
    QVERIFY(jf.open(QIODevice::WriteOnly | QIODevice::Text));
    jf.write(R"({"ts":"2026-12-08T01:02:03.456Z","flow":"replayFlow","node":"n1","passed":true,"value":"11","runId":"replay-run","roundId":1,"recordId":"exec-1"})");
    jf.write("\n");
    jf.write(R"({"flow":"replayFlow","node":"bad","runId":"half-only"})");
    jf.write("\n");
    jf.write(R"({"ts":"2026-12-08T01:02:04.456Z","flow":"replayFlow","node":"n2","passed":true,"value":"22","runId":"replay-run","roundId":1,"recordId":"exec-2"})");
    jf.write("\n");
    jf.write(R"({"ts":"2026-12-08T01:02:05.456Z","flow":"replayFlow","node":"n1","passed":false,"value":"12","runId":"replay-run","roundId":1,"recordId":"exec-3"})");
    jf.write("\n");
    // ts 存在但类型不对：不得静默丢弃后把历史时间改成导入时刻。
    jf.write(R"({"ts":0,"flow":"replayFlow","node":"badts","passed":true})");
    jf.write("\n");
    jf.close();
    int imported = -1, rejected = -1;
    QString replayErr;
    QVERIFY2(AppDatabase::instance()->replayInspectionJsonl(jsonl, &imported, &rejected, &replayErr),
             qPrintable(replayErr));
    QCOMPARE(imported, 3);
    QCOMPARE(rejected, 2);   // 半套身份 + 非法 ts
    QVERIFY(!replayErr.isEmpty());   // 坏行必须留下首条原因，不静默跳过
    QList<InspectionRecord> replayed =
        AppDatabase::instance()->queryRoundResults(QStringLiteral("replay-run"), 1);
    QCOMPARE(replayed.size(), 3);
    int n1Count = 0;
    for (const InspectionRecord &row : replayed) {
        if (row.nodeName == QStringLiteral("n1")) {
            ++n1Count;
            QVERIFY(row.recordId == QStringLiteral("exec-1")
                    || row.recordId == QStringLiteral("exec-3"));
        }
    }
    QCOMPARE(n1Count, 2);   // 同名但 recordId 不同的两次执行都必须保留

    // 幂等：同一份兜底文件再次重放不得新增重复行（按 recordId，而不是 nodeName）。
    int again = -1, rejectedAgain = -1;
    replayErr.clear();
    QVERIFY2(AppDatabase::instance()->replayInspectionJsonl(jsonl, &again, &rejectedAgain, &replayErr),
             qPrintable(replayErr));
    QCOMPARE(again, 0);
    QCOMPARE(rejectedAgain, 2);
    QVERIFY2(replayErr.startsWith(QStringLiteral("第 2 行")), qPrintable(replayErr));
    QCOMPARE(AppDatabase::instance()->queryRoundResults(
                 QStringLiteral("replay-run"), 1).size(), 3);

    // 无坏行的全重复文件：成功跳过，不得误报“轮次批次写库失败”。
    const QString cleanRepeat = m_tempDir.filePath(QStringLiteral("spill-repeat-clean.jsonl"));
    QVERIFY(QFile::copy(jsonl, cleanRepeat));
    {
        QFile cleanFile(cleanRepeat);
        QVERIFY(cleanFile.open(QIODevice::ReadOnly | QIODevice::Text));
        const QByteArray all = cleanFile.readAll();
        cleanFile.close();
        QVERIFY(cleanFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        for (const QByteArray &line : all.split('\n')) {
            if (line.contains("half-only") || line.contains("badts"))
                continue;   // 只留合法且已导入的行，验证“全重复 ⇒ 0 导入 0 拒绝”
            if (!line.trimmed().isEmpty())
                cleanFile.write(line + '\n');
        }
        cleanFile.close();
    }
    int cleanImported = -1, cleanRejected = -1;
    QString cleanError;
    QVERIFY(AppDatabase::instance()->replayInspectionJsonl(
        cleanRepeat, &cleanImported, &cleanRejected, &cleanError));
    QCOMPARE(cleanImported, 0);
    QCOMPARE(cleanRejected, 0);
    QVERIFY2(cleanError.isEmpty(), qPrintable(cleanError));

    // 旧格式没有 recordId：相同内容出现两次代表两次执行；同一文件重放仍须幂等。
    const QString legacyJsonl = m_tempDir.filePath(QStringLiteral("spill-legacy-repeat.jsonl"));
    {
        QFile legacyFile(legacyJsonl);
        QVERIFY(legacyFile.open(QIODevice::WriteOnly | QIODevice::Text));
        const QByteArray row = R"({"ts":"2026-12-08T02:03:04.000Z","flow":"legacy-replay","node":"loopBody","passed":true,"value":"7","runId":"a|b","roundId":1})";
        legacyFile.write(row + "\n" + row + "\n");
        legacyFile.close();
    }
    int legacyImported = 0;
    QString legacyError;
    QVERIFY2(AppDatabase::instance()->replayInspectionJsonl(
                 legacyJsonl, &legacyImported, nullptr, &legacyError), qPrintable(legacyError));
    QCOMPARE(legacyImported, 2);
    QCOMPARE(AppDatabase::instance()->queryRoundResults(QStringLiteral("a|b"), 1).size(), 2);
    QVERIFY2(AppDatabase::instance()->replayInspectionJsonl(
                 legacyJsonl, &legacyImported, nullptr, &legacyError), qPrintable(legacyError));
    QCOMPARE(legacyImported, 0);

    // 无身份历史行保留原 ts，不能在重放时变成导入时刻。
    const QString historyJsonl = m_tempDir.filePath(QStringLiteral("spill-history.jsonl"));
    {
        QFile historyFile(historyJsonl);
        QVERIFY(historyFile.open(QIODevice::WriteOnly | QIODevice::Text));
        historyFile.write(R"({"ts":"2026-11-01T01:02:03.000Z","flow":"history-replay","node":"old","passed":true,"value":"1"})");
        historyFile.close();
    }
    int historyImported = 0;
    QVERIFY2(AppDatabase::instance()->replayInspectionJsonl(
                 historyJsonl, &historyImported, nullptr, &legacyError), qPrintable(legacyError));
    QCOMPARE(historyImported, 1);
    bool foundHistory = false;
    const QList<InspectionRecord> recentHistory = AppDatabase::instance()->queryResults(
        QDateTime(QDate(2026, 11, 1), QTime(0, 0)),
        QDateTime(QDate(2026, 11, 2), QTime(0, 0)), 50);
    for (const InspectionRecord &row : recentHistory) {
        if (row.flowName == QStringLiteral("history-replay")) {
            foundHistory = true;
            QCOMPARE(row.timestamp.toUTC(), QDateTime::fromString(
                QStringLiteral("2026-11-01T01:02:03.000Z"), Qt::ISODateWithMs));
            QVERIFY(row.runId.isEmpty());
            QCOMPARE(row.roundId, quint64(0));
        }
    }
    QVERIFY(foundHistory);

    // 64 位 roundId：超过 INT_MAX 但可由 qint64/JSON 精确表示的值必须接受。
    QVERIFY(parseInspectionReplayLine(
        R"({"flow":"f","node":"n","runId":"big-round","roundId":2147483648})", &r, &err));
    QCOMPARE(r.roundId, quint64(2147483648ULL));
    QVERIFY(!parseInspectionReplayLine(
        R"({"flow":"f","node":"n","runId":"r1","roundId":1.5})", &r, &err));

    // 分页：只取展示所需行，同时返回准确总数。
    QList<InspectionRecord> pageRows;
    int total = 0;
    QVERIFY(AppDatabase::instance()->queryRoundResultsPage(
        QStringLiteral("replay-run"), 1, 2, &pageRows, &total));
    QCOMPARE(total, 3);
    QCOMPARE(pageRows.size(), 2);
}

void DatabaseTest::testCommittedUnknownBatchCanRecoverThroughIdempotentReplay()
{
    // 模拟“首次在线批次实际已提交，但调用方只收到失败”的结果未知窗口：
    // 先用同一批 recordId 成功落库，再执行普通在线写（严格唯一约束）应失败；
    // 随后把同一批原始记录写入 JSONL 并重放，必须全部识别为重复且不增加行。
    // 这里不伪造 SQLite commit 返回码，只验证提交结果未知后的恢复语义。
    const QString runId = QStringLiteral("commit-unknown-run");
    const quint64 roundId = 88;
    const QString recordId1 = QStringLiteral("commit-unknown-node-1");
    const QString recordId2 = QStringLiteral("commit-unknown-summary");
    const QDateTime timestamp = QDateTime::fromString(
        QStringLiteral("2026-12-16T01:02:03.456Z"), Qt::ISODate);

    QList<InspectionRecord> batch;
    InspectionRecord nodeRow;
    nodeRow.flowName = QStringLiteral("commitUnknownFlow");
    nodeRow.nodeName = QStringLiteral("n1");
    nodeRow.passed = true;
    nodeRow.value = QStringLiteral("11");
    nodeRow.timestamp = timestamp;
    nodeRow.runId = runId;
    nodeRow.roundId = roundId;
    nodeRow.recordId = recordId1;
    InspectionRecord summary = nodeRow;
    summary.nodeName = QStringLiteral("(整轮汇总)");
    summary.recordId = recordId2;
    batch = {nodeRow, summary};

    auto *db = AppDatabase::instance();
    QVERIFY(db->saveInspectionResults(batch));
    QCOMPARE(db->queryRoundResults(runId, roundId).size(), 2);

    // 调用方若在“未知”后直接重试在线批次，不允许静默吞掉重复 ID 并报告新一轮成功。
    QVERIFY(!db->saveInspectionResults(batch));
    QCOMPARE(db->queryRoundResults(runId, roundId).size(), 2);

    const QString jsonlPath = m_tempDir.filePath(QStringLiteral("commit-unknown.jsonl"));
    {
        QFile file(jsonlPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        for (const InspectionRecord &record : batch) {
            QJsonObject row;
            row.insert(QStringLiteral("ts"), record.timestamp.toUTC().toString(Qt::ISODateWithMs));
            row.insert(QStringLiteral("flow"), record.flowName);
            row.insert(QStringLiteral("node"), record.nodeName);
            row.insert(QStringLiteral("passed"), record.passed);
            row.insert(QStringLiteral("value"), record.value);
            row.insert(QStringLiteral("runId"), record.runId);
            row.insert(QStringLiteral("roundId"), qint64(record.roundId));
            row.insert(QStringLiteral("recordId"), record.recordId);
            file.write(QJsonDocument(row).toJson(QJsonDocument::Compact));
            file.write("\n");
        }
    }

    int imported = -1;
    int rejected = -1;
    QString error;
    QVERIFY2(db->replayInspectionJsonl(jsonlPath, &imported, &rejected, &error),
             qPrintable(error));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);
    const QList<InspectionRecord> rows = db->queryRoundResults(runId, roundId);
    QCOMPARE(rows.size(), 2);
    QSet<QString> ids;
    for (const InspectionRecord &row : rows)
        ids.insert(row.recordId);
    QCOMPARE(ids, QSet<QString>({recordId1, recordId2}));
}

void DatabaseTest::testRoundIdentityPersistsAndSeparatesRounds()
{
    AppDatabase *db = AppDatabase::instance();
    const QString flowA = QStringLiteral("roundIdentityA");
    const QString flowB = QStringLiteral("roundIdentityB");

    auto makeRecord = [](const QString &flow, const QString &node, bool passed,
                         const QString &runId, quint64 roundId) {
        InspectionRecord record;
        record.flowName = flow;
        record.nodeName = node;
        record.passed = passed;
        record.value = passed ? QStringLiteral("OK") : QStringLiteral("NG");
        record.runId = runId;
        record.roundId = roundId;
        return record;
    };

    QList<InspectionRecord> firstRound{
        makeRecord(flowA, QStringLiteral("node1"), true, flowA + QStringLiteral("#7"), 7),
        makeRecord(flowA, kRoundSummaryNodeName, true, flowA + QStringLiteral("#7"), 7),
    };
    QList<InspectionRecord> secondRound{
        makeRecord(flowA, QStringLiteral("node1"), false, flowA + QStringLiteral("#8"), 8),
        makeRecord(flowA, kRoundSummaryNodeName, false, flowA + QStringLiteral("#8"), 8),
    };
    QList<InspectionRecord> sameSequenceOtherFlow{
        makeRecord(flowB, QStringLiteral("node1"), true, flowB + QStringLiteral("#7"), 7),
        makeRecord(flowB, kRoundSummaryNodeName, true, flowB + QStringLiteral("#7"), 7),
    };
    QVERIFY(db->saveInspectionResults(firstRound));
    QVERIFY(db->saveInspectionResults(secondRound));
    QVERIFY(db->saveInspectionResults(sameSequenceOtherFlow));

    const QList<InspectionRecord> queried =
        db->queryRoundResults(flowA + QStringLiteral("#7"), 7);
    QCOMPARE(queried.size(), 2);
    for (const InspectionRecord &record : queried) {
        QCOMPARE(record.runId, flowA + QStringLiteral("#7"));
        QCOMPARE(record.roundId, quint64(7));
        QCOMPARE(record.flowName, flowA);
    }
    QCOMPARE(queried.at(0).nodeName, QStringLiteral("node1"));
    QCOMPARE(queried.at(1).nodeName, kRoundSummaryNodeName);
    QCOMPARE(db->queryRoundResults(flowA + QStringLiteral("#7"), 7, 1).size(), 1);
    QCOMPARE(db->queryRoundResults(flowA + QStringLiteral("#7"), 7, 0).size(), 2);

    const QList<InspectionRecord> next =
        db->queryRoundResults(flowA + QStringLiteral("#8"), 8);
    QCOMPARE(next.size(), 2);
    QVERIFY(!next.first().passed);
    QCOMPARE(db->queryRoundResults(flowB + QStringLiteral("#7"), 7).size(), 2);
    // 只给 roundId 或只给 runId 都不能模糊匹配。
    QVERIFY(db->queryRoundResults(QString(), 7).isEmpty());
    QVERIFY(db->queryRoundResults(flowA + QStringLiteral("#7"), 0).isEmpty());
    QVERIFY(db->queryRoundResults(flowA + QStringLiteral("#7"), 8).isEmpty());

    // 半套身份是调用方错误：整批/单条都必须显式失败，不能写成无法按轮取回的孤儿行。
    InspectionRecord halfIdentity = firstRound.first();
    halfIdentity.runId.clear();
    halfIdentity.roundId = 7;
    QVERIFY(!db->saveInspectionResults({firstRound.first(), halfIdentity}));
    QVERIFY(db->lastDatabaseError().contains(QStringLiteral("validate record 2")));
    QVERIFY(!db->saveInspectionResult(flowA, QStringLiteral("half"), true,
                                      QStringLiteral("OK"), QString(), 7));
    QVERIFY(!db->saveInspectionResult(flowA, QStringLiteral("half"), true,
                                      QStringLiteral("OK"), flowA + QStringLiteral("#7"), 0));

    // 手工单条写入保持 NULL/0，不继承上一条/上一轮身份。
    QVERIFY(db->saveInspectionResult(flowA, QStringLiteral("manual"), true, QStringLiteral("1")));
    const QList<InspectionRecord> recent = db->queryResults(
        QDateTime::currentDateTime().addYears(-1), QDateTime::currentDateTime().addDays(1), 1000);
    bool foundManual = false;
    for (const InspectionRecord &record : recent) {
        if (record.flowName == flowA && record.nodeName == QStringLiteral("manual")) {
            foundManual = true;
            QVERIFY(record.runId.isEmpty());
            QCOMPARE(record.roundId, quint64(0));
        }
    }
    QVERIFY(foundManual);
}

void DatabaseTest::testDuplicateRecordIdMigrationFailsClosed()
{
    // 旧库已有重复非空 record_id ⇒ 唯一索引迁移必须失败，且此后写入口 fail-closed，
    // 不能"日志报失败、落库照常"（重放的 ON CONFLICT 依赖该索引）。
    QTemporaryDir legacyDir;
    QVERIFY(legacyDir.isValid());
    const QString legacyPath = legacyDir.filePath(QStringLiteral("legacy-dup.db"));
    const QString connectionName = QStringLiteral("legacy_dup_fixture");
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
        for (int i = 0; i < 2; ++i) {
            QVERIFY2(query.exec(QStringLiteral(
                         "INSERT INTO inspection_results (flow_name, node_name, passed, value, record_id) "
                         "VALUES ('f', 'n', 1, 'v', 'dup-record')")),
                     qPrintable(query.lastError().text()));
        }
        probe.close();
    }
    QSqlDatabase::removeDatabase(connectionName);

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreOriginalDatabase = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY(!db->initialize(legacyPath));   // 迁移显式失败
    // fail-closed 体现为写入口拒绝；路径保留供 JSONL 兜底与诊断（清空会静默丢记录）。
    QCOMPARE(db->databasePath(), legacyPath);

    InspectionRecord record;
    record.flowName = QStringLiteral("fail-closed");
    record.nodeName = QStringLiteral("node");
    record.passed = true;
    QVERIFY(!db->saveInspectionResults({record}));   // 写入口拒绝
}

void DatabaseTest::testThreadConnectionFollowsDatabasePath()
{
    // 切换数据库路径后，同一工作线程必须使用指向新库的连接（连接名含路径）。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pathA = dir.filePath(QStringLiteral("a.db"));
    const QString pathB = dir.filePath(QStringLiteral("b.db"));
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });

    QVERIFY2(db->initialize(pathA), qPrintable(db->lastDatabaseError()));
    QVERIFY(db->logOperation(QStringLiteral("u"), QStringLiteral("a"), QStringLiteral("d")));

    class Probe : public QThread
    {
    public:
        std::atomic<bool> ready{false};
        std::atomic<bool> go{false};
        int firstRead = -1;
        int secondRead = -1;
    protected:
        void run() override
        {
            const QDateTime from = QDateTime::currentDateTime().addYears(-1);
            const QDateTime to = QDateTime::currentDateTime().addDays(1);
            firstRead = AppDatabase::instance()->queryOperationLogs(from, to).size();
            ready.store(true);
            while (!go.load(std::memory_order_acquire))
                QThread::yieldCurrentThread();
            secondRead = AppDatabase::instance()->queryOperationLogs(from, to).size();
        }
    } probe;
    probe.start();
    while (!probe.ready.load(std::memory_order_acquire))
        QThread::yieldCurrentThread();
    QVERIFY2(db->initialize(pathB), qPrintable(db->lastDatabaseError()));
    probe.go.store(true, std::memory_order_release);
    QVERIFY(probe.wait(15000));
    QCOMPARE(probe.firstRead, 1);
    QCOMPARE(probe.secondRead, 0);   // 指向新库：不得再读旧库

    // 并发重叠窗口：初始化线程切换路径时，工作线程持续读取路径并查询。
    // 路径快照必须让 databasePath()/threadDatabase() 不与 QString 写入竞争；
    // 查询可能落在切换前或切换后的库，因此不断言行数，只要求接口安全返回。
    std::atomic<bool> stop{false};
    std::atomic<int> failures{0};
    class ConcurrentProbe : public QThread
    {
    public:
        std::atomic<bool> *stop = nullptr;
        std::atomic<int> *failures = nullptr;
    protected:
        void run() override
        {
            const QDateTime from = QDateTime::currentDateTime().addYears(-1);
            const QDateTime to = QDateTime::currentDateTime().addDays(1);
            while (!stop->load(std::memory_order_acquire)) {
                const QString path = AppDatabase::instance()->databasePath();
                if (path.isEmpty())
                    failures->fetch_add(1, std::memory_order_relaxed);
                const auto rows = AppDatabase::instance()->queryOperationLogs(from, to);
                Q_UNUSED(rows);
                QThread::yieldCurrentThread();
            }
        }
    } concurrent;
    concurrent.stop = &stop;
    concurrent.failures = &failures;
    concurrent.start();
    for (int i = 0; i < 6; ++i) {
        if (!db->initialize(i % 2 == 0 ? pathA : pathB))
            failures.fetch_add(1, std::memory_order_relaxed);
    }
    stop.store(true, std::memory_order_release);
    QVERIFY(concurrent.wait(15000));
    QCOMPARE(failures.load(), 0);
}

void DatabaseTest::testLegacyResultsSchemaMigratesWithoutRewritingHistory()
{
    QTemporaryDir legacyDir;
    QVERIFY(legacyDir.isValid());
    const QString legacyPath = legacyDir.filePath(QStringLiteral("legacy-results.db"));
    const QString connectionName = QStringLiteral("legacy_results_fixture");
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
                     "timestamp DATETIME DEFAULT CURRENT_TIMESTAMP)")),
                 qPrintable(query.lastError().text()));
        QVERIFY2(query.exec(QStringLiteral(
                     "INSERT INTO inspection_results (flow_name, node_name, passed, value) "
                     "VALUES ('legacyFlow', 'legacyNode', 1, 'old')")),
                 qPrintable(query.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(connectionName);

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    // QVERIFY 会提前 return：无论迁移断言成败，都必须恢复后续用例使用的原库，
    // 否则一个夹具失败会伪装成整串后续用例的“缺列/无表”。
    const auto restoreOriginalDatabase = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY2(db->initialize(legacyPath), qPrintable(db->lastDatabaseError()));
    // 重复初始化必须幂等；若每次都盲目 ADD COLUMN，这里会因 duplicate column 失败。
    QVERIFY2(db->initialize(legacyPath), qPrintable(db->lastDatabaseError()));

    const QList<InspectionRecord> rows = db->queryResults(
        QDateTime::currentDateTime().addYears(-1), QDateTime::currentDateTime().addDays(1), 50);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().flowName, QStringLiteral("legacyFlow"));
    QCOMPARE(rows.first().nodeName, QStringLiteral("legacyNode"));
    QVERIFY(rows.first().runId.isEmpty());
    QCOMPARE(rows.first().roundId, quint64(0));

    InspectionRecord modern;
    modern.flowName = QStringLiteral("legacyFlow");
    modern.nodeName = kRoundSummaryNodeName;
    modern.passed = true;
    modern.value = QStringLiteral("OK");
    modern.runId = QStringLiteral("legacyFlow#1");
    modern.roundId = 1;
    QVERIFY(db->saveInspectionResults({modern}));
    QCOMPARE(db->queryRoundResults(modern.runId, modern.roundId).size(), 1);
}

// P1：`UPDATE/DELETE 影响 0 行` 过去也算成功。改口令那条尤其危险——出厂口令守卫按
// "调用方报成功"就认为口令已改，实际库里还是 admin/admin（解锁了提示却什么都没改）。
// 现在 0 行 = 失败，并且失败必须留下一条能显示给现场的原因文本。
void DatabaseTest::testZeroRowWritesAreFailures()
{
    AppDatabase *db = AppDatabase::instance();
    const QString ghost = QStringLiteral("p1_ghost_user");

    // 反向对照（只差"账户是否存在"这一处）：真存在的账户必须照样成功，
    // 否则本条判据就退化成"永远失败"，那等于什么都没测。
    QVERIFY2(db->addUser(QStringLiteral("p1_probe_user"), QStringLiteral("pw"), QStringLiteral("Operator")),
             "探针账户创建失败");
    QVERIFY2(db->changeUserPassword(QStringLiteral("p1_probe_user"), QStringLiteral("pw2")),
             "已存在账户改口令应当成功");
    QVERIFY2(db->removeUser(QStringLiteral("p1_probe_user")),
             "已存在账户删除应当成功");

    QVERIFY2(!db->changeUserPassword(ghost, QStringLiteral("pw2")),
             "不存在的账户改口令却报成功（出厂口令仍在使用却被判已解锁）");
    const QString whyChange = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-ZEROROW changeUserPassword:") << whyChange;
    QVERIFY2(!whyChange.isEmpty(), "返回 false 却没有诊断文本，调用方无从显示原因");
    QVERIFY2(whyChange.contains(QStringLiteral("op=changeUserPassword")), qPrintable(whyChange));
    QVERIFY2(whyChange.contains(QStringLiteral("stage=affected")), qPrintable(whyChange));
    QVERIFY2(whyChange.contains(QStringLiteral("open=yes")), qPrintable(whyChange));

    QVERIFY2(!db->removeUser(ghost), "删除不存在的账户却报成功");
    const QString whyRemove = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-ZEROROW removeUser:") << whyRemove;
    QVERIFY2(whyRemove.contains(QStringLiteral("op=removeUser")), qPrintable(whyRemove));
    QVERIFY2(whyRemove.contains(QStringLiteral("stage=affected")), qPrintable(whyRemove));
}

// P1 的负向半边：表不在（等价于"库从未初始化"这条现场路径）时
//   ① 写必须判失败；② 原因必须是 prepare 阶段的真错，而不是被 exec 冒名顶替的
//   "Parameter count mismatch"；③「数据记录」算子不得因此绿灯，且要把原因写进 lastError。
// 历史实现三处都缺：prepare 返回值没人查、RecordNode 把 bool 丢掉、main() 把 initialize() 丢掉。
// U-97：读侧原来"prepare 根本不查、exec 查了也只是 return records"，而
// lastDatabaseError() 的成功路径不清空，所以空表 + 旧原因会一起送到界面上。
// 本腿钉住：① 健康库上读照旧成功（否则就退化成"读永远失败"）；② users 表删掉后
// 读失败要留痕，op= 是读自己的名字；③ 那一条不是上一笔写失败留下的旧串。
void DatabaseTest::testReadFailureIsAlsoVisible()
{
    AppDatabase *db = AppDatabase::instance();

    // 反向守栏：健康库上读必须照旧有结果，否则本腿什么都没测
    const QList<InspectionRecord> okRows = db->queryResults(
        QDateTime::currentDateTime().addYears(-1),
        QDateTime::currentDateTime().addDays(1), 500);
    const QList<UserRecord> okUsers = db->queryUsers();
    QVERIFY2(!okRows.isEmpty(), "健康库上 queryResults 读不到行，反向守栏先红");
    QVERIFY2(!okUsers.isEmpty(), "健康库上 queryUsers 读不到账户（seedAdmin 没生效）");
    const QList<AlarmRecord> okAlarms = db->queryAlarms(
        QDateTime::currentDateTime().addYears(-1),
        QDateTime::currentDateTime().addDays(1), 500);
    const QList<OperationLogRecord> okLogs = db->queryOperationLogs(
        QDateTime::currentDateTime().addYears(-1),
        QDateTime::currentDateTime().addDays(1), 500);
    qDebug().noquote() << QStringLiteral("P1-READ-CONTROL alarms=%1 logs=%2")
                          .arg(okAlarms.size()).arg(okLogs.size());

    // 先制造一笔写失败的旧串，后面要证明读失败不会拿它冒充自己
    QVERIFY2(!db->changeUserPassword(QStringLiteral("p1_read_ghost"), QStringLiteral("x")),
             "删表前改一个不存在的账户口令却报成功");
    const QString writeWhy = db->lastDatabaseError();
    QVERIFY2(writeWhy.contains(QStringLiteral("op=changeUserPassword")), qPrintable(writeWhy));

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                      QStringLiteral("p1_probe_read"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery drop(probe);
        QVERIFY2(drop.exec(QStringLiteral("DROP TABLE users")), qPrintable(drop.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p1_probe_read"));

    // ① 读失败：返回值照旧是空/假（本轮不改返回值，只让它开口）
    // ② 留痕：串记的是"最近一次"，所以每次调用之后各取一次、各断一条，
    //    不能攒着——第二枚读的 op= 盖掉第一枚的那枚正是头注释写明的契约。
    QCOMPARE(db->queryUsers().size(), 0);
    const QString usersWhy = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-READ-FAILURE queryUsers:") << usersWhy;
    QVERIFY2(usersWhy.contains(QStringLiteral("op=queryUsers")), qPrintable(usersWhy));
    QVERIFY2(usersWhy.contains(QStringLiteral("no such table: users")), qPrintable(usersWhy));

    // U-97 那时这条只能断言「不是 true」——因为 false 同时说得出「已改掉」和「读不到」。
    // 判据换成三态后必须点名 Unreadable，否则那两种意思又一次共用一个答案。
    QVERIFY2(db->adminPasswordState() == AdminPasswordState::Unreadable,
             "users 表已删除，adminPasswordState 却交出了 InUse/Retired 这种实答案");
    const QString factoryWhy = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-READ-FAILURE adminPasswordState:") << factoryWhy;
    QVERIFY2(factoryWhy.contains(QStringLiteral("op=adminPasswordState")),
             qPrintable(factoryWhy));
    QVERIFY2(factoryWhy.contains(QStringLiteral("no such table: users")), qPrintable(factoryWhy));

    // ③ 两枚都不是上一笔写失败那条旧串（U-97 修的就是这个）
    QVERIFY2(usersWhy != writeWhy && factoryWhy != writeWhy,
             "读失败把上一笔写失败的旧串原样交了出来——调用方会把上一轮的错当这次的错");
    QVERIFY2(!usersWhy.contains(QStringLiteral("op=changeUserPassword"))
             && !factoryWhy.contains(QStringLiteral("op=changeUserPassword")),
             qPrintable(usersWhy + QStringLiteral(" / ") + factoryWhy));

    // 把 users 表建回来（DDL 与 AppDatabase::createTables 同一份），
    // 并用一次能读回自己的写证明读路径在活表上照旧工作
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                      QStringLiteral("p1_probe_restore"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery make(probe);
        QVERIFY2(make.exec(QStringLiteral(
            "CREATE TABLE users ("
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  name TEXT UNIQUE NOT NULL,"
            "  password_hash TEXT NOT NULL,"
            "  role TEXT NOT NULL DEFAULT 'Operator',"
            "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP)")),
                 qPrintable(make.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p1_probe_restore"));
    QVERIFY2(db->addUser(QStringLiteral("p1_after_restore"), QStringLiteral("pw"),
                          QStringLiteral("Operator")),
             "users 表建回来之后 addUser 却失败");
    const QList<UserRecord> back = db->queryUsers();
    QCOMPARE(back.size(), 1);
    QVERIFY2(db->removeUser(QStringLiteral("p1_after_restore")),
             "读路径恢复之后 removeUser 却失败");
    QCOMPARE(db->queryUsers().size(), 0);
}

// 出厂口令判定的三形各自要有一条能推动它的断言。这条判据是写操作闸的唯一入口，
// 旧口径里 false 一次说出「已改掉」和「读不到」两种意思，后者会把闸放开。
void DatabaseTest::testAdminPasswordStateIsThreeValued()
{
    AppDatabase *db = AppDatabase::instance();
    QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                  QStringLiteral("p13_probe_state"));
    probe.setDatabaseName(db->databasePath());
    QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));

    QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users")).isEmpty());
    QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
    // ① 读到了，确实在用：出厂哈希由 createPasswordHash 现做，不靠上一腿留下的行
    QVERIFY(probeExec(probe, QStringLiteral(
        "INSERT INTO users (name, password_hash, role) VALUES ('admin', '%1', 'Admin')")
        .arg(AppDatabase::createPasswordHash(QStringLiteral("admin")))).isEmpty());
    const bool inUse = db->adminPasswordState() == AdminPasswordState::InUse;
    QVERIFY2(inUse, "刚播种成 admin/admin 却读不出「出厂口令在用」");

    // ② 读到了，确实没在用：把口令改掉，判定必须跟着翻面
    QVERIFY2(db->changeUserPassword(QStringLiteral("admin"), QStringLiteral("Rk7!retiredOnce")),
             "改口令失败，本腿的第二个形状就没有夹具");
    const bool retired = db->adminPasswordState() == AdminPasswordState::Retired;
    QVERIFY2(retired, "口令已改掉却读不出 Retired（那 InUse 这一格也无从信）");

    // ③ 判定做不出来：表整个不在。
    // DROP 之前先把此刻那条串抄下来：lastDatabaseError() 的成功路径不清空，而本套件前面已有
    // 一条腿写过 op=adminPasswordState —— 只断言 contains(op=) 会被上一格留下的旧串满足（A1 那臂
    // 摘掉 exec 留痕时这条腿就是不红的）。要求新串与旧串不同，这一格才说的是「这次」。
    const QString staleBeforeMissing = db->lastDatabaseError();
    QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE users")).isEmpty());
    const AdminPasswordState unreadable = db->adminPasswordState();
    const QString whyUnreadable = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P13-ADMIN-STATE")
                       << QStringLiteral("in_use=%1 retired=%2 unreadable=%3")
                              .arg(inUse ? "yes" : "no")
                              .arg(retired ? "yes" : "no")
                              .arg(unreadable == AdminPasswordState::Unreadable ? "yes" : "no")
                              << whyUnreadable;
    QVERIFY2(unreadable == AdminPasswordState::Unreadable,
             "users 表已不存在，判定却交出了一个实答案（闸会照那个答案放开）");
    QVERIFY2(whyUnreadable.contains(QStringLiteral("op=adminPasswordState")),
             qPrintable(whyUnreadable));
    QVERIFY2(whyUnreadable != staleBeforeMissing,
             "读不到时交回的还是上一格那条旧串——本轮接上的正是这一格的留痕");

    // ④ 恢复对照：表建回来判定重新做得出来——没有这一格，③ 只是「永远判不出」
    QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
    QVERIFY2(db->adminPasswordState() == AdminPasswordState::Retired,
             "表建回来（空表）应读得出 Retired，本腿前面对 ③ 的判定才不是环境假象");

    probe.close();
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_state"));
}

// 登录页那条「首次使用」分支的判据。空表与读不到都必须能被区分开：
// 走错方向的后果是凭空建一个 Admin 账户并当场给它 Admin 会话。
void DatabaseTest::testAccountSurfaceSeparatesEmptyFromUnreadable()
{
    AppDatabase *db = AppDatabase::instance();
    QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                  QStringLiteral("p13_probe_surface"));
    probe.setDatabaseName(db->databasePath());
    QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));

    QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users")).isEmpty());
    QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
    const bool emptyIsNone = db->accountSurface() == AccountSurface::NoneYet;
    QVERIFY2(emptyIsNone, "空 users 表读不出 NoneYet：首装分支从此永远进不去（那也是另一种错）");

    // 有账户：同一张表里插一行，判据必须翻面（与上一格只差「表里有没有行」）
    QVERIFY(probeExec(probe, QStringLiteral(
        "INSERT INTO users (name, password_hash, role) VALUES ('surface', 'x', 'Operator')")).isEmpty());
    const bool hasOne = db->accountSurface() == AccountSurface::HasAccounts;
    QVERIFY2(hasOne, "表里有一行却读不出 HasAccounts");

    // 读不出来：整张表不在。同上一条腿：先抄下此刻的旧串，再要求新串与它不同。
    const QString staleBeforeSurface = db->lastDatabaseError();
    QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE users")).isEmpty());
    const AccountSurface unreadable = db->accountSurface();
    const QString why = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P13-ACCOUNT-SURFACE")
                       << QStringLiteral("empty_none=%1 one_has=%2 missing_unreadable=%3")
                              .arg(emptyIsNone ? "yes" : "no")
                              .arg(hasOne ? "yes" : "no")
                              .arg(unreadable == AccountSurface::Unreadable ? "yes" : "no")
                              << why;
    QVERIFY2(unreadable == AccountSurface::Unreadable,
             "users 表已不存在，accountSurface 却与「一个账户都没有」共用一个答案");
    QVERIFY2(why.contains(QStringLiteral("op=accountSurface")), qPrintable(why));
    QVERIFY2(why != staleBeforeSurface,
             "读不出来的那一格交回的是上一格的旧串，不是这次的判定");

    // 恢复对照
    QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
    QVERIFY2(db->accountSurface() == AccountSurface::NoneYet,
             "表建回来应重新读得出 NoneYet");

    probe.close();
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_surface"));
}

// authenticateUser 的 false 有两种来历，界面只能显示其中一种。
// 反向对照只差「库能不能读」这一处：健康库上的错口令必须仍然报 readFailed=no。
void DatabaseTest::testReadFailureIsNotMistakenForWrongPassword()
{
    AppDatabase *db = AppDatabase::instance();
    QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                  QStringLiteral("p13_probe_auth"));
    probe.setDatabaseName(db->databasePath());
    QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));

    QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users")).isEmpty());
    bool readFailedBad = false;
    const bool rejectedNoDb = !db->authenticateUser(QStringLiteral("admin"),
                                                   QStringLiteral("whatever"), &readFailedBad);
    QVERIFY2(rejectedNoDb, "库读不到却登录成功");
    QVERIFY2(readFailedBad,
             "读不到用户表被报成「口令错」：现场会把一次数据库故障当成操作员打错字");

    // 反向对照：表在、账户在、口令打错 —— 这时 readFailed 必须为假
    QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
    QVERIFY(probeExec(probe, QStringLiteral(
        "INSERT INTO users (name, password_hash, role) VALUES ('admin', '%1', 'Admin')")
        .arg(AppDatabase::createPasswordHash(QStringLiteral("S3cret!NotFactory")))).isEmpty());
    bool readFailedWrong = true;
    const bool rejectedWrongPw = !db->authenticateUser(QStringLiteral("admin"),
                                                      QStringLiteral("wrong-password"),
                                                      &readFailedWrong);
    bool readFailedOk = true;
    const bool accepted = db->authenticateUser(QStringLiteral("admin"),
                                              QStringLiteral("S3cret!NotFactory"),
                                              &readFailedOk);
    qDebug().noquote() << QStringLiteral("P13-AUTH-OUTLET")
                       << QStringLiteral("nodb_readfailed=%1 wrongpw_readfailed=%2 "
                                         "wrongpw_rejected=%3 good_accepted=%4 good_readfailed=%5")
                              .arg(readFailedBad ? "yes" : "no")
                              .arg(readFailedWrong ? "yes" : "no")
                              .arg(rejectedWrongPw ? "yes" : "no")
                              .arg(accepted ? "yes" : "no")
                              .arg(readFailedOk ? "yes" : "no");
    QVERIFY2(rejectedWrongPw && !readFailedWrong,
             "口令打错却被报成读不到（那是把另一个方向折了，同样是不分三态）");
    QVERIFY2(accepted && !readFailedOk, "健康库上的正确口令应登录成功且不带读失败");

    probe.close();
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_auth"));
}

void DatabaseTest::testLegacyHashesAuthenticateAndUpgrade()
{
    AppDatabase *db = AppDatabase::instance();
    const QString path = db->databasePath();
    QVERIFY2(!path.isEmpty(), "databasePath 为空，本腿无从定位库文件");

    // 遗留格式二：无盐单轮 SHA-256（最早的形态）
    const QString legacy0 = QString::fromLatin1(
        QCryptographicHash::hash(QStringLiteral("Legacy0!pw").toUtf8(),
                                 QCryptographicHash::Sha256).toHex());
    // 遗留格式一：盐 + 12000 轮自制迭代链。测试侧按历史算法复算同一串，
    // 复算步数与 AppDatabase.cpp 里 stretchHashLegacy 的常量同值：抬那格要同批抬这里。
    const QByteArray salt =
        QByteArray::fromHex(QByteArrayLiteral("a1b2c3d4e5f60718293a4b5c6d7e8f90"));
    QByteArray chain = QCryptographicHash::hash(salt + QStringLiteral("Legacy1!pw").toUtf8(),
                                                QCryptographicHash::Sha256);
    for (int i = 1; i < 12000; ++i) {
        chain = QCryptographicHash::hash(chain + QStringLiteral("Legacy1!pw").toUtf8(),
                                         QCryptographicHash::Sha256);
    }
    const QString legacy1 = QString::fromLatin1(salt.toHex()) + QLatin1Char(':')
                          + QString::fromLatin1(chain.toHex());

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p13_probe_kdf"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        const QString dropErr = probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users"));
        QVERIFY2(dropErr.isEmpty(), qPrintable(dropErr));
        const QString ddlErr = probeExec(probe, kUsersDdl);
        QVERIFY2(ddlErr.isEmpty(), qPrintable(ddlErr));
        const QString ins0Err = probeExec(probe, QStringLiteral(
            "INSERT INTO users (name, password_hash, role) VALUES ('legacy0', '%1', 'Admin')")
            .arg(legacy0));
        QVERIFY2(ins0Err.isEmpty(), qPrintable(ins0Err));
        const QString ins1Err = probeExec(probe, QStringLiteral(
            "INSERT INTO users (name, password_hash, role) VALUES ('legacy1', '%1', 'Admin')")
            .arg(legacy1));
        QVERIFY2(ins1Err.isEmpty(), qPrintable(ins1Err));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_kdf"));

    // 两种旧格式都要能登进来：KDF 换构造不许把现场已存的账户锁在门外
    bool readFailedL0 = true;
    const bool okL0 = db->authenticateUser(QStringLiteral("legacy0"),
                                           QStringLiteral("Legacy0!pw"), &readFailedL0);
    QVERIFY2(okL0 && !readFailedL0, "旧无盐哈希登不进（KDF 换构造必须带走旧账）");
    bool readFailedL1 = true;
    const bool okL1 = db->authenticateUser(QStringLiteral("legacy1"),
                                           QStringLiteral("Legacy1!pw"), &readFailedL1);
    QVERIFY2(okL1 && !readFailedL1, "旧自制迭代链哈希登不进（KDF 换构造必须带走旧账）");

    // 旧格式的错口令也要拒：两条旧分支的摘要比对同走恒时（恒真红臂红的就是这两枚钉）
    QVERIFY(!AppDatabase::verifyPassword(QStringLiteral("NotThe!Legacy0"), legacy0));
    QVERIFY(!AppDatabase::verifyPassword(QStringLiteral("NotThe!Legacy1"), legacy1));

    // 登录成功那一刻两行都被换写成 PBKDF2 token
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p13_probe_kdf2"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery check(probe);
        QVERIFY2(check.exec(QStringLiteral(
                     "SELECT name, password_hash FROM users ORDER BY name")),
                 qPrintable(check.lastError().text()));
        int seen = 0;
        bool sawL0 = false;
        bool sawL1 = false;
        while (check.next()) {
            const QString token = check.value(1).toString();
            const QString name = check.value(0).toString();
            QVERIFY2(token.startsWith(QStringLiteral("pbkdf2$")),
                     qPrintable(QStringLiteral("%1 未被换写成 PBKDF2 token：%2")
                                    .arg(name, token)));
            if (name == QStringLiteral("legacy0")) sawL0 = true;
            if (name == QStringLiteral("legacy1")) sawL1 = true;
            ++seen;
        }
        QCOMPARE(seen, 2);
        QVERIFY2(sawL0 && sawL1, "换写后两行旧账缺行");
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_kdf2"));

    // 换写后的第二遍登录走新 token：同一口令原样登进
    bool readFailedAgain = true;
    QVERIFY2(db->authenticateUser(QStringLiteral("legacy0"), QStringLiteral("Legacy0!pw"),
                                  &readFailedAgain) && !readFailedAgain,
             "换写成 PBKDF2 token 后登不进");
    QVERIFY2(db->authenticateUser(QStringLiteral("legacy1"), QStringLiteral("Legacy1!pw"),
                                  &readFailedAgain) && !readFailedAgain,
             "换写成 PBKDF2 token 后登不进");

    // 收自己：users 表退回空表形状（与邻腿约定的状态）
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p13_probe_kdf3"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        const QString dropErr = probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users"));
        QVERIFY2(dropErr.isEmpty(), qPrintable(dropErr));
        const QString ddlErr = probeExec(probe, kUsersDdl);
        QVERIFY2(ddlErr.isEmpty(), qPrintable(ddlErr));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p13_probe_kdf3"));
}

void DatabaseTest::testWriteFailureIsVisibleAndNotMisleading()
{
    AppDatabase *db = AppDatabase::instance();
    const QString path = db->databasePath();
    QVERIFY2(!path.isEmpty(), "databasePath 为空，本腿无从定位库文件");

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                      QStringLiteral("p1_probe_conn"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery drop(probe);
        QVERIFY2(drop.exec(QStringLiteral("DROP TABLE IF EXISTS inspection_results")),
                 qPrintable(drop.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p1_probe_conn"));

    // ①② 的判据共用一个谓词：真原因必须在，误导性那句必须不在。
    // stage 为什么不钉死：实测同一条 INSERT 在同一条连接上**第一次**失败在 exec()
    // （driver="no such table: ... Unable to fetch row"），**第二次**失败在 prepare()
    // （driver="no such table: ... Unable to execute statement"）——因为 SQLite 的模式缓存
    // 要等第一次 step 失败才刷新。这正好是"prepare 与 exec 两个返回值都必须查"的实证：
    // 只查其中一个，另一条路径就会退化成历史日志里那句 "Parameter count mismatch"。
    const auto realReason = [](const QString &text, const QString &op) {
        const bool stageKnown = text.contains(QStringLiteral("stage=prepare"))
                             || text.contains(QStringLiteral("stage=exec"));
        return text.contains(QStringLiteral("op=") + op)
            && stageKnown
            && text.contains(QStringLiteral("no such table: inspection_results"))
            && !text.contains(QStringLiteral("Parameter count mismatch"));
    };

    // ① 单条写（「数据记录」算子走的那条）
    QVERIFY2(!db->saveInspectionResult(QStringLiteral("p1Flow"), QStringLiteral("p1Node"),
                                       true, QStringLiteral("1.0")),
             "检测结果表已不存在，单条写却报成功");
    const QString single = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-MISSING-TABLE single:") << single;
    QVERIFY2(realReason(single, QStringLiteral("saveInspectionResult")), qPrintable(single));

    // ② 整批写（执行器轮末走的那条），op 里要带本轮条数——丢了几个必须能从原因里读出来
    QList<InspectionRecord> batch;
    InspectionRecord r;
    r.flowName = QStringLiteral("p1Flow");
    r.nodeName = QStringLiteral("p1Node");
    r.passed = true;
    r.value = QStringLiteral("2.0");
    batch.append(r);
    QVERIFY2(!db->saveInspectionResults(batch), "检测结果表已不存在，批量写却报成功");
    const QString grouped = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-MISSING-TABLE batch:") << grouped;
    QVERIFY2(realReason(grouped, QStringLiteral("saveInspectionResults(1)")), qPrintable(grouped));

    // 重放遇到真实写库失败也必须返回 false，不能只在 firstError 里留原因后报成功。
    const QString failedReplay = m_tempDir.filePath(QStringLiteral("failed-replay.jsonl"));
    {
        QFile failedFile(failedReplay);
        QVERIFY(failedFile.open(QIODevice::WriteOnly | QIODevice::Text));
        failedFile.write(R"({"flow":"replayFailure","node":"n","passed":true,"value":"1","recordId":"failed-record"})");
        failedFile.close();
    }
    int replayImported = -1;
    int replayRejected = -1;
    QString replayFailure;
    QVERIFY2(!db->replayInspectionJsonl(failedReplay, &replayImported,
                                        &replayRejected, &replayFailure),
             "数据库表缺失时重放仍返回成功");
    QCOMPARE(replayImported, 0);
    QCOMPARE(replayRejected, 0);
    QVERIFY(replayFailure.contains(QStringLiteral("no such table: inspection_results")));

    // ③ 算子侧：这种库上「数据记录」绝不绿灯，且原因能被界面显示
    RecordNode node;
    node.init();
    node.setParam(QStringLiteral("flowName"), QStringLiteral("p1RecordFlow"));
    node.setInputData(0, QSharedPointer<DataObject>::create(DataObject::DataType::String,
                                                            QVariant(QStringLiteral("9.9"))));
    QVERIFY2(!node.execute(), "落库失败时数据记录算子仍判成功（检测结果静默丢失）");
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "判红却没写 moduleStatus，界面看不到红灯");
    const QString reason = node.getParam(QStringLiteral("lastError")).toString();
    qDebug().noquote() << QStringLiteral("P1-MISSING-TABLE recordNodeReason:") << reason;
    QVERIFY2(!reason.isEmpty(), "判红没有原因文本");
    QVERIFY2(reason.contains(QStringLiteral("检测结果未写入数据库")), qPrintable(reason));
    // 原因里必须带着"为什么"（而不是只有节点名）：这是现场能否自查的分界
    QVERIFY2(reason.contains(QStringLiteral("no such table: inspection_results")), qPrintable(reason));

    // ③b 恢复表后同一节点成功轮必须作废上一轮原因（直接 run 不经 process 清场）
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p1_restore_conn"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery q(probe);
        QVERIFY2(q.exec(QStringLiteral(
                       "CREATE TABLE IF NOT EXISTS inspection_results ("
                       " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                       " flow_name TEXT NOT NULL, node_name TEXT NOT NULL,"
                       " passed INTEGER NOT NULL, value TEXT,"
                       " timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,"
                       " run_id TEXT, round_id INTEGER, record_id TEXT, image_path TEXT)")),
                 qPrintable(q.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p1_restore_conn"));
    node.setInputData(0, QSharedPointer<DataObject>::create(DataObject::DataType::String,
                                                           QVariant(QStringLiteral("9.9"))));
    // 不预置 moduleStatus：直接 run() 失败→成功后必须自行恢复 true
    node.run();
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "表恢复后数据记录应写库成功且恢复 moduleStatus=true");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "数据记录失败→成功残留上一轮原因");
    QVERIFY2(node.getOutputData(0), "数据记录成功轮应输出 passed");
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p1_drop_conn"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery q(probe);
        QVERIFY2(q.exec(QStringLiteral("DROP TABLE IF EXISTS inspection_results")),
                 qPrintable(q.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p1_drop_conn"));
    // 直接 run() 成功→失败轮必须清掉上一轮 passed 输出并判红写原因
    node.run();
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "表被删除后直接 run 必须判红");
    QVERIFY2(!node.getOutputData(0),
             "数据记录直接 run 失败轮不得残留上一轮 passed 输出");
    QVERIFY2(node.getParam(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("no such table: inspection_results")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // ④ prepare 阶段：把本线程那条连接关掉再写一次。
    // 这才是现场那句 "Parameter count mismatch" 的形状：连接没打开 ⇒ prepare() 直接失败，
    // 而旧实现不查它的返回值 ⇒ exec() 拿 0 个占位符去配 4 个绑定值 ⇒ 报出一句与真因无关的话。
    // 连接名不硬编码：按"库文件路径"从登记表里找 AppDatabase 自己建的那条。
    QString ownerConn;
    const QStringList names = QSqlDatabase::connectionNames();
    for (const QString &n : names) {
        if (QSqlDatabase::database(n, false).databaseName() == path) {
            ownerConn = n;
            break;
        }
    }
    QVERIFY2(!ownerConn.isEmpty(), "没找到 AppDatabase 为这个库文件建的连接");
    QSqlDatabase::database(ownerConn, false).close();
    QVERIFY2(!db->saveInspectionResult(QStringLiteral("p1Flow2"), QStringLiteral("p1Node2"),
                                       true, QStringLiteral("3.0")),
             "连接已关闭，写库却报成功");
    const QString notOpen = db->lastDatabaseError();
    qDebug().noquote() << QStringLiteral("P1-NOT-OPEN single:") << notOpen;
    QVERIFY2(notOpen.contains(QStringLiteral("stage=prepare")), qPrintable(notOpen));
    QVERIFY2(notOpen.contains(QStringLiteral("open=no")), qPrintable(notOpen));
    QVERIFY2(!notOpen.contains(QStringLiteral("Parameter count mismatch")), qPrintable(notOpen));
    QSqlDatabase::database(ownerConn, false).open();   // 开回去：本腿排最后，但析构路径仍会读库
}

void DatabaseTest::testLowIterationTokenIsUpgradedOnLogin()
{
    // P2-1（2026-10-30）：kHashIterations 60000 → 210000 之后
    // ① 新口令一律走新轮数；② 库里已有的 60000 轮 token 仍能登录，**登录成功即被换写成新轮数**
    //（读侧照旧按 token 自报轮数校验，所以抬值不会把老账号锁在门外）。
    const QString fresh = AppDatabase::createPasswordHash(QStringLiteral("Probe!pw"));
    QVERIFY2(fresh.startsWith(QStringLiteral("pbkdf2$210000$")),
             qPrintable(QStringLiteral("新口令没用 210000 轮：%1").arg(fresh.left(28))));

    AppDatabase *db = AppDatabase::instance();
    const QString path = db->databasePath();
    QVERIFY2(!path.isEmpty(), "databasePath 为空，本腿无从定位库文件");

    // 造一个 60000 轮的老 token
    const QByteArray salt = QByteArray::fromHex(QByteArrayLiteral("00112233445566778899aabbccddeeff"));
    const QByteArray dk = SchemeCrypto::pbkdf2HmacSha256(
        QStringLiteral("Old!pw").toUtf8(), salt, 60000, 32);
    const QString oldToken = QStringLiteral("pbkdf2$60000$%1$%2")
                                 .arg(QString::fromLatin1(salt.toHex()),
                                      QString::fromLatin1(dk.toHex()));

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p21_probe_kdf"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QVERIFY(probeExec(probe, QStringLiteral("DROP TABLE IF EXISTS users")).isEmpty());
        QVERIFY(probeExec(probe, kUsersDdl).isEmpty());
        QVERIFY(probeExec(probe, QStringLiteral(
            "INSERT INTO users (name, password_hash, role) VALUES ('olditer', '%1', 'Admin')")
            .arg(oldToken)).isEmpty());
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p21_probe_kdf"));

    // 老 token 仍能登录（不能把现场已存账号锁在门外）
    bool readFailed = true;
    QVERIFY2(db->authenticateUser(QStringLiteral("olditer"), QStringLiteral("Old!pw"), &readFailed),
             "60000 轮的老 token 登不进来了");
    QVERIFY2(!readFailed, "健康库上的正确口令被报成读失败");

    // 登录成功之后应已被换写成当前轮数
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p21_probe_kdf2"));
        probe.setDatabaseName(path);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery q(probe);
        QVERIFY(q.exec(QStringLiteral("SELECT password_hash FROM users WHERE name = 'olditer'")));
        QVERIFY(q.next());
        const QString stored = q.value(0).toString();
        QVERIFY2(stored.startsWith(QStringLiteral("pbkdf2$210000$")),
                 qPrintable(QStringLiteral("老 token 没有被升级：%1").arg(stored.left(28))));
        // 升级后的串仍要能校验同一个口令
        QVERIFY(AppDatabase::verifyPassword(QStringLiteral("Old!pw"), stored));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p21_probe_kdf2"));
}

void DatabaseTest::concurrentReadDoesNotBlockWriter()
{
    // r19 P1-2：原先 25 处一把 s_dbMutex，GUI 大查询会堵住执行器的轮末落库。
    // 这条腿钉的是**真并发**：写线程在一次长事务里持锁期间，读线程必须仍能完成查询。
    // 旧的单锁形态下读只能等写放锁 → readsDuringWrites 为 0 → 判红。
    AppDatabase *db = AppDatabase::instance();
    QVERIFY2(!db->databasePath().isEmpty(), "本腿需要一条可用的数据库连接");

    // 自给自足：前面的用例（testReadFailureIsAlsoVisible）会故意把库弄坏来测失败可见性，
    // 这里自己把表建好，不依赖任何前置状态
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p12_setup"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery q(probe);
        QVERIFY2(q.exec(QStringLiteral(
                       "CREATE TABLE IF NOT EXISTS inspection_results ("
                       " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                       " flow_name TEXT NOT NULL, node_name TEXT NOT NULL,"
                       " passed INTEGER NOT NULL, value TEXT,"
                       " timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,"
                       " run_id TEXT, round_id INTEGER, record_id TEXT, image_path TEXT)")),
                 qPrintable(q.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p12_setup"));

    // 一批足够大：让单次写事务持续几十毫秒以上（给读线程稳定的重叠窗口）
    QList<InspectionRecord> big;
    for (int i = 0; i < 20000; ++i) {
        InspectionRecord r;
        r.flowName = QStringLiteral("P12-并发腿-自清理");
        r.nodeName = QStringLiteral("节点%1").arg(i);
        r.passed = true;
        r.value = QString::number(i);
        r.timestamp = QDateTime::currentDateTime();
        big << r;
    }

    std::atomic<bool> writerDone(false);
    std::atomic<int> writes(0);
    std::atomic<int> readsDuringWrites(0);
    std::atomic<int> readsTotal(0);

    std::thread reader([&]() {
        while (!writerDone) {
            // 用「写锁被持有」这个可观测事实判重叠（2026-10-30）：时序采样会被
            // 「置标志与抢锁之间的空隙」骗过（实测踩过，单锁形态也判绿）。
            const bool heldBefore = AppDatabase::writeLockHeldForTest();
            db->queryResults(QDateTime(), QDateTime(), 500);
            if (heldBefore && AppDatabase::writeLockHeldForTest())
                ++readsDuringWrites;
            ++readsTotal;
        }
    });
    // 先让读者转起来，再开始写（否则可能整个写事务发生在读者被调度之前）
    QThread::msleep(20);

    std::thread writer([&]() {
        const bool ok = db->saveInspectionResults(big);
        if (ok)
            ++writes;
        writerDone = true;
    });

    writer.join();
    reader.join();

    QCOMPARE(int(writes), 1);                 // 长事务本身要成功

    // 自清理：这批 2 万行会打乱后续用例（如 testPurge）的取数假设，用完即删
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p12_cleanup"));
        probe.setDatabaseName(db->databasePath());
        if (probe.open()) {
            QSqlQuery q(probe);
            q.exec(QStringLiteral("DELETE FROM inspection_results WHERE flow_name = 'P12-并发腿-自清理'"));
            probe.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("p12_cleanup"));
    }
    QVERIFY2(int(readsTotal) > 0, "读线程一次都没跑");
    QVERIFY2(int(readsDuringWrites) > 0,
             "写持锁期间读一次都没完成：读仍被写挡住（全局锁没拆开）");
}


void DatabaseTest::purgeAlsoCoversFeatureSamples()
{
    // r19 P2：feature_samples 用的是 created_at（其余表是 timestamp），原先不在清理名单里。
    AppDatabase *db = AppDatabase::instance();
    QVERIFY2(!db->databasePath().isEmpty(), "本腿需要一条可用的数据库连接");

    const QString oldTs = QDateTime::currentDateTimeUtc().addDays(-30)
                              .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p2b2_probe"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        QSqlQuery q(probe);
        QVERIFY2(q.exec(QStringLiteral(
                       "CREATE TABLE IF NOT EXISTS feature_samples ("
                       " id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, detector TEXT,"
                       " image BLOB, keypoints BLOB, descriptors BLOB,"
                       " kp_rows INTEGER, kp_cols INTEGER, kp_type INTEGER,"
                       " desc_rows INTEGER, desc_cols INTEGER, desc_type INTEGER,"
                       " created_at DATETIME)")),
                 qPrintable(q.lastError().text()));
        QVERIFY2(q.exec(QStringLiteral("DELETE FROM feature_samples")),
                 qPrintable(q.lastError().text()));
        QVERIFY2(q.exec(QStringLiteral(
                       "INSERT INTO feature_samples (name, detector, keypoints, descriptors,"
                       " desc_rows, desc_cols, desc_type, created_at) "
                       "VALUES ('ancient', 'sift', zeroblob(0), zeroblob(0), 0, 0, 0, '%1')").arg(oldTs)),
                 qPrintable(q.lastError().text()));
        // 同时留一条"新鲜"的，必须活着
        QVERIFY2(q.exec(QStringLiteral(
                       "INSERT INTO feature_samples (name, detector, keypoints, descriptors,"
                       " desc_rows, desc_cols, desc_type, created_at) "
                       "VALUES ('fresh', 'sift', zeroblob(0), zeroblob(0), 0, 0, 0, '%1')")
                       .arg(QDateTime::currentDateTimeUtc()
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))),
                 qPrintable(q.lastError().text()));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p2b2_probe"));

    QVERIFY(db->purgeOldRecords(7) >= 1);   // 30 天前那条要删掉

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p2b2_verify"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY(probe.open());
        QSqlQuery q(probe);
        QVERIFY(q.exec(QStringLiteral("SELECT name FROM feature_samples")));
        QStringList names;
        while (q.next())
            names << q.value(0).toString();
        probe.close();
        QSqlDatabase::removeDatabase(QStringLiteral("p2b2_verify"));
        QVERIFY2(!names.contains(QStringLiteral("ancient")),
                 "feature_samples 的过期行没被清理（P2）");
        QVERIFY2(names.contains(QStringLiteral("fresh")), "保留窗口内的行被误删");
    }
}

void DatabaseTest::purgeCoversAllFourTables()
{
    // OP-072：保留清理必须同时覆盖 alarms / inspection_results / operation_logs / feature_samples
    // 四张表，且只删窗外行；漏掉任意一张都会让该表长期只增不减。
    auto *db = AppDatabase::instance();
    const QString oldTs = QDateTime::currentDateTimeUtc().addDays(-40)
                              .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString freshTs = QDateTime::currentDateTimeUtc()
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString oldTag = QStringLiteral("purge4_old_%1")
                               .arg(QDateTime::currentMSecsSinceEpoch());
    const QString freshTag = oldTag + QStringLiteral("_fresh");

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p4_probe"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        auto exec = [&probe](const QString &sql) {
            QSqlQuery q(probe);
            QVERIFY2(q.exec(sql), qPrintable(q.lastError().text()));
        };
        exec(QStringLiteral("INSERT INTO alarms (module,level,message,timestamp) VALUES "
                            "('%1','Error','old','%2'),('%3','Error','fresh','%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        exec(QStringLiteral("INSERT INTO inspection_results (flow_name,node_name,passed,value,timestamp) "
                            "VALUES ('%1','n',1,'0','%2'),('%3','n',1,'0','%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        exec(QStringLiteral("INSERT INTO operation_logs (user,action,detail,timestamp) VALUES "
                            "('%1','purge','old','%2'),('%3','purge','fresh','%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        exec(QStringLiteral("INSERT INTO feature_samples (name,detector,keypoints,descriptors,"
                            "desc_rows,desc_cols,desc_type,created_at) VALUES "
                            "('%1','sift',zeroblob(0),zeroblob(0),0,0,0,'%2'),"
                            "('%3','sift',zeroblob(0),zeroblob(0),0,0,0,'%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p4_probe"));

    QVERIFY2(db->purgeOldRecords(7) >= 4,
             "purgeOldRecords(7) 未同时清理四张表的窗外行");

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p4_verify"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        auto countRows = [&probe](const QString &sql, const QString &arg) -> int {
            QSqlQuery q(probe);
            if (!q.prepare(sql))
                return -1;
            q.addBindValue(arg);
            if (!q.exec())
                return -1;
            return q.next() ? q.value(0).toInt() : -1;
        };
        const QString alarmSql = QStringLiteral("SELECT COUNT(*) FROM alarms WHERE module=?");
        const QString resultSql =
            QStringLiteral("SELECT COUNT(*) FROM inspection_results WHERE flow_name=?");
        const QString logSql = QStringLiteral("SELECT COUNT(*) FROM operation_logs WHERE user=?");
        const QString sampleSql = QStringLiteral("SELECT COUNT(*) FROM feature_samples WHERE name=?");
        QCOMPARE(countRows(alarmSql, oldTag), 0);
        QCOMPARE(countRows(alarmSql, freshTag), 1);
        QCOMPARE(countRows(resultSql, oldTag), 0);
        QCOMPARE(countRows(resultSql, freshTag), 1);
        QCOMPARE(countRows(logSql, oldTag), 0);
        QCOMPARE(countRows(logSql, freshTag), 1);
        QCOMPARE(countRows(sampleSql, oldTag), 0);
        QCOMPARE(countRows(sampleSql, freshTag), 1);
        // 清理本腿新插入的保留窗内探针行，避免污染其它用例的计数。
        const QStringList cleanups{
            QStringLiteral("DELETE FROM alarms WHERE module='%1'").arg(freshTag),
            QStringLiteral("DELETE FROM inspection_results WHERE flow_name='%1'").arg(freshTag),
            QStringLiteral("DELETE FROM operation_logs WHERE user='%1'").arg(freshTag),
            QStringLiteral("DELETE FROM feature_samples WHERE name='%1'").arg(freshTag),
        };
        for (const QString &sql : cleanups) {
            QSqlQuery cleanup(probe);
            QVERIFY2(cleanup.exec(sql), qPrintable(cleanup.lastError().text()));
        }
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p4_verify"));
}

void DatabaseTest::purgeReportsIncompleteWhenOneTableFails()
{
    // OP-072：任一表 DELETE 失败时清理结果必须显式标记不完整（complete=false），
    // 其它表仍继续清理、失败原因留在 lastDatabaseError，不能静默当作全部成功。
    auto *db = AppDatabase::instance();
    const QString oldTs = QDateTime::currentDateTimeUtc().addDays(-40)
                              .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString freshTs = QDateTime::currentDateTimeUtc()
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString oldTag = QStringLiteral("purgefail_old_%1")
                               .arg(QDateTime::currentMSecsSinceEpoch());
    const QString freshTag = oldTag + QStringLiteral("_fresh");
    const QString triggerName = QStringLiteral("purge_fail_probe");
    // 无论断言在哪一步失败，都还原触发器与探针行，避免污染后续用例。
    const auto cleanup = qScopeGuard([triggerName, oldTag, freshTag]() {
        {
            QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                           QStringLiteral("p5_cleanup"));
            probe.setDatabaseName(AppDatabase::instance()->databasePath());
            if (probe.open()) {
                QSqlQuery q(probe);
                q.exec(QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(triggerName));
                q.exec(QStringLiteral("DELETE FROM operation_logs WHERE user IN ('%1','%2')")
                          .arg(oldTag, freshTag));
                q.exec(QStringLiteral("DELETE FROM alarms WHERE module IN ('%1','%2')")
                          .arg(oldTag, freshTag));
                probe.close();
            }
        }
        QSqlDatabase::removeDatabase(QStringLiteral("p5_cleanup"));
    });

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p5_probe"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        auto exec = [&probe](const QString &sql) {
            QSqlQuery q(probe);
            QVERIFY2(q.exec(sql), qPrintable(q.lastError().text()));
        };
        exec(QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(triggerName));
        exec(QStringLiteral("CREATE TRIGGER %1 BEFORE DELETE ON operation_logs "
                            "BEGIN SELECT RAISE(ABORT, 'purge blocked'); END")
                 .arg(triggerName));
        exec(QStringLiteral("INSERT INTO alarms (module,level,message,timestamp) VALUES "
                            "('%1','Error','old','%2'),('%3','Error','fresh','%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        exec(QStringLiteral("INSERT INTO operation_logs (user,action,detail,timestamp) VALUES "
                            "('%1','purge','old','%2'),('%3','purge','fresh','%4')")
                 .arg(oldTag, oldTs, freshTag, freshTs));
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p5_probe"));

    bool complete = true;
    const int removed = db->purgeOldRecords(7, &complete);
    QVERIFY2(!complete, "单表 DELETE 失败时清理仍报告为完整");
    QVERIFY2(removed >= 1, "单表失败不应阻断其它表的过期行清理");
    const QString why = db->lastDatabaseError();
    QVERIFY2(why.contains(QStringLiteral("purgeOldRecords operation_logs")),
             qPrintable(QStringLiteral("失败表未写入 lastDatabaseError：%1").arg(why)));

    {
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                       QStringLiteral("p5_verify"));
        probe.setDatabaseName(db->databasePath());
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        auto countRows = [&probe](const QString &sql, const QString &arg) -> int {
            QSqlQuery q(probe);
            if (!q.prepare(sql))
                return -1;
            q.addBindValue(arg);
            if (!q.exec())
                return -1;
            return q.next() ? q.value(0).toInt() : -1;
        };
        QCOMPARE(countRows(QStringLiteral("SELECT COUNT(*) FROM alarms WHERE module=?"), oldTag), 0);
        QCOMPARE(countRows(QStringLiteral("SELECT COUNT(*) FROM alarms WHERE module=?"), freshTag), 1);
        QCOMPARE(countRows(QStringLiteral("SELECT COUNT(*) FROM operation_logs WHERE user=?"), oldTag), 1);
        QCOMPARE(countRows(QStringLiteral("SELECT COUNT(*) FROM operation_logs WHERE user=?"), freshTag), 1);
        probe.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("p5_verify"));
}

void DatabaseTest::testOperationLogUserFilterPushedDown()
{
    auto *db = AppDatabase::instance();
    QVERIFY(db->logOperation(QStringLiteral("audit_user_a"), QStringLiteral("审计测试"), QStringLiteral("a")));
    QVERIFY(db->logOperation(QStringLiteral("audit_user_b"), QStringLiteral("审计测试"), QStringLiteral("b")));

    const QDateTime from = QDateTime::currentDateTime().addDays(-1);
    const QDateTime to = QDateTime::currentDateTime().addDays(1);
    const auto all = db->queryOperationLogs(from, to, 500);
    const auto only = db->queryOperationLogs(from, to, 500, QStringLiteral("audit_user_b"));
    QVERIFY(!only.isEmpty());
    QVERIFY2(only.size() < all.size(), "用户过滤须下推到 SQL，不能先截断再内存过滤");
    for (const OperationLogRecord &r : only)
        QCOMPARE(r.user, QStringLiteral("audit_user_b"));
}

void DatabaseTest::testFailedInitializeIsFailClosedAndRecoverable()
{
    // 外部路径不可用（这里是目录而非数据库文件）：初始化必须显式失败，
    // 失败后写入必须被拒绝（不能“日志报失败但照常写”），恢复到可用路径后重新工作。
    AppDatabase *db = AppDatabase::instance();
    const QString goodPath = m_tempDir.filePath(QStringLiteral("test.db"));
    QVERIFY(!db->initialize(m_tempDir.path()));
    // 失败也不得清空路径：轮末记录交付要靠它把失败批次落 JSONL 兜底。
    QCOMPARE(db->databasePath(), m_tempDir.path());
    QCOMPARE(db->addAlarm(QStringLiteral("initFailProbe"), QStringLiteral("Error"),
                          QStringLiteral("must be rejected")), -1);
    QVERIFY(db->initialize(goodPath));
    QVERIFY(db->addAlarm(QStringLiteral("initFailProbe"), QStringLiteral("Error"),
                         QStringLiteral("recovered")) > 0);
}

void DatabaseTest::testCommittedDataSurvivesWalSnapshotWithoutCleanClose()
{
    // 崩溃恢复口径：不做干净关闭，只把 db + -wal（+ -shm）原样拷走，
    // 重新打开副本后已提交记录必须还在。任何“备份”若漏掉 WAL 就会丢已提交数据。
    AppDatabase *db = AppDatabase::instance();
    const QString srcPath = m_tempDir.filePath(QStringLiteral("test.db"));
    const QString marker = QStringLiteral("wal_snapshot_probe");
    QVERIFY(db->saveInspectionResult(marker, QStringLiteral("node"), true,
                                     QStringLiteral("1"), QStringLiteral("run-wal"), 3));

    QTemporaryDir restoreDir;
    QVERIFY(restoreDir.isValid());
    const QString restored = restoreDir.filePath(QStringLiteral("restored.db"));
    QVERIFY(QFile::copy(srcPath, restored));
    for (const QString &suffix : {QStringLiteral("-wal"), QStringLiteral("-shm")}) {
        if (QFile::exists(srcPath + suffix))
            QVERIFY(QFile::copy(srcPath + suffix, restored + suffix));
    }

    QVERIFY(db->initialize(restored));
    const QList<InspectionRecord> rows = db->queryResults(
        QDateTime::currentDateTime().addYears(-1), QDateTime::currentDateTime().addYears(1),
        500, marker);
    QVERIFY2(!rows.isEmpty(), "db+WAL 快照重开后已提交记录丢失");

    // 还原测试套件的共享库，后续用例不受影响。
    QVERIFY(db->initialize(srcPath));
}

void DatabaseTest::testClearAlarmsRespectsWriteGateAndRole()
{
    AppDatabase *db = AppDatabase::instance();
    SessionManager *sm = SessionManager::instance();
    const QString oldUser = sm->currentUser();
    const QString oldRole = sm->currentRole();
    const bool oldBlocked = sm->writesBlocked();
    const auto restoreSession = qScopeGuard([=]() {
        if (oldUser.isEmpty())
            sm->logout();
        else
            sm->login(oldUser, oldRole);
        sm->setWritesBlocked(oldBlocked);
    });
    sm->logout();
    sm->setWritesBlocked(false);

    QVERIFY2(db->addAlarm(QStringLiteral("UT_OP083_ALARM"), QStringLiteral("Warning"),
                          QStringLiteral("alarm gate keep")) > 0,
             "报警夹具写入失败");
    const QDateTime now = QDateTime::currentDateTime();
    const auto alarmCount = [&]() {
        return db->queryAlarms(now.addDays(-1), now.addDays(1), 100).size();
    };
    QVERIFY(alarmCount() >= 1);

    sm->setWritesBlocked(true);
    QVERIFY2(!AppDatabase::clearAlarmsRefusalReason().isEmpty(), "写闸下缺少拒绝理由");
    QVERIFY2(!db->clearAlarms(), "写闸下仍能清空报警历史");
    QVERIFY2(alarmCount() >= 1, "写闸下拒绝后原报警不得丢失");

    sm->setWritesBlocked(false);
    sm->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = AppDatabase::clearAlarmsRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权清空报警历史")), qPrintable(roleReason));
    QVERIFY2(!db->clearAlarms(), "Operator 不得清空报警历史");
    QVERIFY2(alarmCount() >= 1, "Operator 拒绝后原报警不得丢失");

    sm->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(AppDatabase::clearAlarmsRefusalReason().isEmpty());
    QVERIFY2(db->clearAlarms(), "Engineer 应可清空报警历史");
    QCOMPARE(alarmCount(), 0);
}

void DatabaseTest::testUserManagementDialogReadOnlyState()
{
    SessionManager *sm = SessionManager::instance();
    const QString oldUser = sm->currentUser();
    const QString oldRole = sm->currentRole();
    const bool oldBlocked = sm->writesBlocked();
    const auto restoreSession = qScopeGuard([=]() {
        if (oldUser.isEmpty())
            sm->logout();
        else
            sm->login(oldUser, oldRole);
        sm->setWritesBlocked(oldBlocked);
    });
    sm->logout();
    sm->setWritesBlocked(false);

    UserManagementDialog dlg;
    auto *addBtn = dlg.findChild<QPushButton *>(QStringLiteral("userMgmtAddBtn"));
    auto *removeBtn = dlg.findChild<QPushButton *>(QStringLiteral("userMgmtRemoveBtn"));
    auto *closeBtn = dlg.findChild<QPushButton *>(QStringLiteral("userMgmtCloseBtn"));
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("userMgmtReadOnlyHint"));
    QVERIFY2(addBtn && removeBtn && closeBtn && hint, "用户管理对话框缺少只读态定位控件");

    QVERIFY(!UserManagementDialog::writeRefusalReason().isEmpty());
    QVERIFY(!addBtn->isEnabled() && !removeBtn->isEnabled());
    QVERIFY(closeBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("只读")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("当前角色无权管理用户")), qPrintable(hint->text()));

    sm->login(QStringLiteral("admin"), QStringLiteral("Admin"));
    QVERIFY(UserManagementDialog::writeRefusalReason().isEmpty());
    QVERIFY(addBtn->isEnabled() && removeBtn->isEnabled());
    QVERIFY(hint->isHidden());

    sm->setWritesBlocked(true);
    QVERIFY(!UserManagementDialog::writeRefusalReason().isEmpty());
    QVERIFY(!addBtn->isEnabled() && !removeBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("只读")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("出厂默认口令")), qPrintable(hint->text()));

    sm->setWritesBlocked(false);
    sm->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY(!addBtn->isEnabled() && !removeBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("当前角色无权管理用户")), qPrintable(hint->text()));

    sm->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(!addBtn->isEnabled() && !removeBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("当前角色无权管理用户")), qPrintable(hint->text()));

    sm->login(QStringLiteral("admin"), QStringLiteral("Admin"));
    QVERIFY(addBtn->isEnabled() && removeBtn->isEnabled());
    QVERIFY(hint->isHidden());

    sm->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QStringList seen;
    const auto invokeWatched = [&](const char *method) {
        seen.clear();
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, [&]() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (!w->isVisible())
                    continue;
                if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                    seen.append(QStringLiteral("QMessageBox:") + mb->text());
                    if (auto *ok = mb->button(QMessageBox::Ok))
                        ok->click();
                    else
                        mb->accept();
                } else if (auto *qd = qobject_cast<QDialog *>(w)) {
                    seen.append(QString::fromLatin1(w->metaObject()->className()));
                    qd->reject();
                }
            }
        });
        timer.start(80);
        const bool invoked = QMetaObject::invokeMethod(&dlg, method, Qt::DirectConnection);
        timer.stop();
        return invoked;
    };
    QVERIFY(invokeWatched("onAddUser"));
    QVERIFY2(seen.size() == 1 && seen.first().contains(QStringLiteral("用户管理操作未执行")),
             qPrintable(seen.join(QStringLiteral("|"))));
    QVERIFY(invokeWatched("onRemoveUser"));
    QVERIFY2(seen.size() == 1 && seen.first().contains(QStringLiteral("用户管理操作未执行")),
             qPrintable(seen.join(QStringLiteral("|"))));
}

QTEST_MAIN(DatabaseTest)
#include "database_test.moc"
