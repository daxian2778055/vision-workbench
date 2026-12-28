// WS-11：操作员看板（产量看板数值口径 + 运行界面控件渲染 + 与统计报表同源）。
#include <QtTest>
#include <QDate>
#include <QLabel>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>

#include "AppDatabase.h"
#include "InspectionRecord.h"
#include "MainWindow.h"
#include "OperatorBoard.h"
#include "RuntimeInterface.h"
#include "RuntimeInterfaceView.h"
#include "SessionManager.h"
#include "StatisticsReport.h"

namespace {

InspectionRecord summaryRecord(const QString &flow, bool passed, const QDateTime &ts,
                               const QString &runId, quint64 roundId)
{
    InspectionRecord r;
    r.flowName = flow;
    r.nodeName = kRoundSummaryNodeName;
    r.passed = passed;
    r.value = passed ? QStringLiteral("OK") : QStringLiteral("NG");
    r.timestamp = ts;
    r.runId = runId;
    r.roundId = roundId;
    r.recordId = QStringLiteral("%1-%2").arg(runId).arg(roundId);
    return r;
}

RuntimeInterface boardLayout(const QString &flow, int period)
{
    RuntimeInterface layout;
    RuntimeControl ctrl;
    ctrl.type = RuntimeControlType::StatsBoard;
    ctrl.title = QStringLiteral("看板");
    ctrl.geometry = QRect(0, 0, 520, 150);
    ctrl.statsFlow = flow;
    ctrl.statsPeriod = period;
    layout.pages[0].controls.append(ctrl);
    return layout;
}

} // namespace

class OperatorBoardTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();

    void computeWithoutRoundsShowsPlaceholders();
    void computeWithRoundsMatchesReportSummary();
    void computeCycleAndUph();
    void controlJsonRoundTrip();
    void viewRendersBroadcastValues();
    void mainWindowBoardMatchesStatisticsReport();

private:
    QTemporaryDir m_settingsDir;
    MainWindow *m_window = nullptr;
};

void OperatorBoardTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("OperatorBoardTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("welcome/dontShow"), true);
    QSettings().sync();
}

void OperatorBoardTest::cleanup()
{
    if (m_window) {
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
}

void OperatorBoardTest::computeWithoutRoundsShowsPlaceholders()
{
    StatisticsReport::Summary empty;
    const OperatorBoardValues v = OperatorBoard::compute(empty, 0.0);
    QVERIFY(!v.hasRounds);
    QCOMPARE(OperatorBoard::totalRoundsText(v), QStringLiteral("0"));
    QCOMPARE(OperatorBoard::okRoundsText(v), QStringLiteral("0"));
    QCOMPARE(OperatorBoard::ngRoundsText(v), QStringLiteral("0"));
    QCOMPARE(OperatorBoard::yieldText(v), QStringLiteral("--"));
    QCOMPARE(OperatorBoard::cycleText(v), QStringLiteral("--"));
    QCOMPARE(OperatorBoard::uphText(v), QStringLiteral("--"));
}

void OperatorBoardTest::computeWithRoundsMatchesReportSummary()
{
    QList<InspectionRecord> records;
    const QDateTime now = QDateTime::currentDateTime();
    for (int i = 0; i < 9; ++i)
        records.append(summaryRecord(QStringLiteral("流程A"), true, now, QStringLiteral("r"), quint64(i + 1)));
    records.append(summaryRecord(QStringLiteral("流程A"), false, now, QStringLiteral("r"), 10));
    // 另一条流程的记录不参与流程A的统计
    records.append(summaryRecord(QStringLiteral("流程B"), false, now, QStringLiteral("r2"), 1));

    const StatisticsReport::Summary summary =
        StatisticsReport::compute(records, QStringLiteral("流程A"), StatisticsReport::Granularity::ByDay);
    QVERIFY(summary.hasRounds);
    QCOMPARE(summary.totalRounds, 10);
    QCOMPARE(summary.okRounds, 9);
    QCOMPARE(summary.ngRounds, 1);

    const OperatorBoardValues v = OperatorBoard::compute(summary, 100.0, QStringLiteral("流程A"));
    QVERIFY(v.hasRounds);
    QCOMPARE(v.totalRounds, 10);
    QCOMPARE(v.okRounds, 9);
    QCOMPARE(v.ngRounds, 1);
    QCOMPARE(v.yieldPercent, summary.yieldPercent);
    QCOMPARE(OperatorBoard::yieldText(v), QStringLiteral("90.00%"));
    QCOMPARE(v.flowName, QStringLiteral("流程A"));
}

void OperatorBoardTest::computeCycleAndUph()
{
    StatisticsReport::Summary summary;
    summary.hasRounds = true;
    summary.totalRounds = 2;
    summary.okRounds = 2;
    summary.yieldPercent = 100.0;

    OperatorBoardValues v = OperatorBoard::compute(summary, 250.0);
    QCOMPARE(v.cycleMs, 250.0);
    QCOMPARE(v.uph, 14400);   // 3600 * 1000 / 250
    QCOMPARE(OperatorBoard::cycleText(v), QStringLiteral("250.0 ms"));
    QCOMPARE(OperatorBoard::uphText(v), QStringLiteral("14400"));

    // 节拍无效/非有限：按无数据处理，不显示 0 或负值
    v = OperatorBoard::compute(summary, 0.0);
    QCOMPARE(v.cycleMs, 0.0);
    QCOMPARE(v.uph, 0);
    QCOMPARE(OperatorBoard::cycleText(v), QStringLiteral("--"));
    QCOMPARE(OperatorBoard::uphText(v), QStringLiteral("--"));

    v = OperatorBoard::compute(summary, -5.0);
    QCOMPARE(v.cycleMs, 0.0);
    QCOMPARE(OperatorBoard::uphText(v), QStringLiteral("--"));
}

void OperatorBoardTest::controlJsonRoundTrip()
{
    RuntimeControl ctrl;
    ctrl.type = RuntimeControlType::StatsBoard;
    ctrl.title = QStringLiteral("产量看板");
    ctrl.geometry = QRect(10, 20, 520, 150);
    ctrl.statsFlow = QStringLiteral("流程A");
    ctrl.statsPeriod = 2;

    RuntimeInterfacePage page;
    page.controls.append(ctrl);
    const QJsonObject json = page.toJson();
    RuntimeInterfacePage back;
    QVERIFY(back.fromJson(json));
    QCOMPARE(back.controls.size(), 1);
    const RuntimeControl &c = back.controls.first();
    QCOMPARE(c.type, RuntimeControlType::StatsBoard);
    QCOMPARE(c.statsFlow, QStringLiteral("流程A"));
    QCOMPARE(c.statsPeriod, 2);
    QCOMPARE(c.displayTitle(), QStringLiteral("产量看板"));

    // 越界区间读入钳制到 0..3
    QJsonObject bad = json;
    QJsonArray controls = bad.value(QStringLiteral("controls")).toArray();
    QJsonObject c0 = controls.at(0).toObject();
    c0[QStringLiteral("statsPeriod")] = 99;
    controls[0] = c0;
    bad[QStringLiteral("controls")] = controls;
    RuntimeInterfacePage clamped;
    QVERIFY(clamped.fromJson(bad));
    QCOMPARE(clamped.controls.first().statsPeriod, 3);

    RuntimeControlType parsed = RuntimeControlType::TextLabel;
    QVERIFY(runtimeControlTypeFromName(QStringLiteral("产量看板"), parsed));
    QCOMPARE(parsed, RuntimeControlType::StatsBoard);
    QCOMPARE(runtimeControlTypeName(RuntimeControlType::StatsBoard), QStringLiteral("产量看板"));
}

void OperatorBoardTest::viewRendersBroadcastValues()
{
    RuntimeInterfaceView view;
    view.setInterface(boardLayout(QStringLiteral("流程A"), 0));
    QCOMPARE(view.statsBoardKeys(), QStringList{QStringLiteral("流程A") + QChar(0x1f) + QStringLiteral("0")});

    auto *total = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsTotal"));
    auto *ok = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsOk"));
    auto *ng = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsNg"));
    auto *yield = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsYield"));
    auto *cycle = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsCycle"));
    auto *uph = view.findChild<QLabel *>(QStringLiteral("RuntimeStatsUph"));
    QVERIFY(total && ok && ng && yield && cycle && uph);
    QVERIFY(total->text().contains(QStringLiteral("--")));

    StatisticsReport::Summary summary;
    summary.hasRounds = true;
    summary.totalRounds = 4;
    summary.okRounds = 3;
    summary.ngRounds = 1;
    summary.yieldPercent = 75.0;
    const OperatorBoardValues values = OperatorBoard::compute(summary, 200.0, QStringLiteral("流程A"));

    // 流程/区间不匹配：不更新
    RuntimeInterfaceView::broadcastStatsBoard(QStringLiteral("流程B"), 0, values);
    QVERIFY(total->text().contains(QStringLiteral("--")));

    RuntimeInterfaceView::broadcastStatsBoard(QStringLiteral("流程A"), 0, values);
    QVERIFY2(total->text().contains(QStringLiteral("4")), qPrintable(total->text()));
    QVERIFY2(ok->text().contains(QStringLiteral("3")), qPrintable(ok->text()));
    QVERIFY2(ng->text().contains(QStringLiteral("1")), qPrintable(ng->text()));
    QVERIFY2(yield->text().contains(QStringLiteral("75.00%")), qPrintable(yield->text()));
    QVERIFY2(cycle->text().contains(QStringLiteral("200.0 ms")), qPrintable(cycle->text()));
    QVERIFY2(uph->text().contains(QStringLiteral("18000")), qPrintable(uph->text()));
}

void OperatorBoardTest::mainWindowBoardMatchesStatisticsReport()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("board.db"))),
             qPrintable(db->lastDatabaseError()));

    const QDateTime now = QDateTime::currentDateTime();
    QList<InspectionRecord> records;
    for (int i = 0; i < 3; ++i)
        records.append(summaryRecord(QStringLiteral("看板流程"), true, now, QStringLiteral("run-board"), quint64(i + 1)));
    records.append(summaryRecord(QStringLiteral("看板流程"), false, now, QStringLiteral("run-board"), 4));
    records.append(summaryRecord(QStringLiteral("其它流程"), true, now, QStringLiteral("run-other"), 1));
    QVERIFY2(db->saveInspectionResults(records), qPrintable(db->lastDatabaseError()));

    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());

    m_window->m_runtimeView->setInterface(boardLayout(QStringLiteral("看板流程"), 0));
    m_window->updateStatsBoardsNow();

    auto *total = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsTotal"));
    auto *ok = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsOk"));
    auto *ng = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsNg"));
    auto *yield = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsYield"));
    QVERIFY(total && ok && ng && yield);

    // 与统计报表同一查询、同一计算：今天 + 该流程
    const QDateTime todayStart(QDate::currentDate(), QTime(0, 0, 0));
    const QList<InspectionRecord> reportRecords =
        db->queryResults(todayStart, QDateTime::currentDateTime(), 200000, QStringLiteral("看板流程"));
    const StatisticsReport::Summary summary =
        StatisticsReport::compute(reportRecords, QStringLiteral("看板流程"),
                                  StatisticsReport::Granularity::ByDay);
    QVERIFY(summary.hasRounds);
    QCOMPARE(summary.totalRounds, 4);
    QCOMPARE(summary.okRounds, 3);
    QCOMPARE(summary.ngRounds, 1);

    QVERIFY2(total->text().contains(QString::number(summary.totalRounds)), qPrintable(total->text()));
    QVERIFY2(ok->text().contains(QString::number(summary.okRounds)), qPrintable(ok->text()));
    QVERIFY2(ng->text().contains(QString::number(summary.ngRounds)), qPrintable(ng->text()));
    QVERIFY2(yield->text().contains(QStringLiteral("%1%").arg(summary.yieldPercent, 0, 'f', 2)),
             qPrintable(yield->text()));

    // 全部流程：另一条流程的 1 轮也计入
    m_window->m_runtimeView->setInterface(boardLayout(QString(), 0));
    // setInterface 用 deleteLater 销毁旧页控件：先兑现延迟删除，findChild 才不会取到旧标签
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    m_window->updateStatsBoardsNow();
    total = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsTotal"));
    ok = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsOk"));
    ng = m_window->m_runtimeView->findChild<QLabel *>(QStringLiteral("RuntimeStatsNg"));
    QVERIFY(total && ok && ng);
    QVERIFY2(total->text().contains(QStringLiteral("5")), qPrintable(total->text()));
    QVERIFY2(ok->text().contains(QStringLiteral("4")), qPrintable(ok->text()));
    QVERIFY2(ng->text().contains(QStringLiteral("1")), qPrintable(ng->text()));
}

QTEST_MAIN(OperatorBoardTest)
#include "operator_board_test.moc"
