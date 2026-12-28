// WS-10：连续 NG 报警（达到 N 件触发一次、出现 OK 后复位、默认关闭、可选联动停止 + 配置读写与对话框控件）。
#include <QtTest>
#include <QCheckBox>
#include <QDir>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>

#include "ConsecutiveNgMonitor.h"
#include "ReportAutoExport.h"
#include "SessionManager.h"
#include "StatisticsReportDialog.h"

class ConsecutiveNgTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();

    void defaultDisabledDoesNothing();
    void raisesOnceAtThresholdAndLatches();
    void okResetsAndAllowsRetrigger();
    void stopOnAlarmRequestsStopOnlyOnRaise();
    void configChangeResetsState();
    void invalidConfigDoesNotEvaluate();
    void textMentionsCounts();
    void configRoundTripAndGate();
    void statisticsDialogControls();

private:
    QTemporaryDir m_settingsDir;
};

void ConsecutiveNgTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("ConsecutiveNgTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().sync();
}

void ConsecutiveNgTest::cleanup()
{
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
    QSettings settings;
    settings.remove(QStringLiteral("reporting"));
    settings.sync();
}

void ConsecutiveNgTest::defaultDisabledDoesNothing()
{
    ConsecutiveNgMonitor monitor;
    QVERIFY(!monitor.config().enabled);
    for (int i = 0; i < 10; ++i) {
        const ConsecutiveNgMonitor::Result r = monitor.evaluate(false);
        QVERIFY(!r.evaluated);
        QVERIFY(!r.alarmRaised);
        QVERIFY(!r.requestStop);
    }
    QCOMPARE(monitor.consecutiveNg(), 0);
    QVERIFY(!monitor.alarmLatched());
}

void ConsecutiveNgTest::raisesOnceAtThresholdAndLatches()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 3;
    ConsecutiveNgMonitor monitor(cfg);

    ConsecutiveNgMonitor::Result r = monitor.evaluate(false);
    QVERIFY(r.evaluated);
    QCOMPARE(r.consecutiveNg, 1);
    QVERIFY(!r.alarmRaised);

    r = monitor.evaluate(false);
    QCOMPARE(r.consecutiveNg, 2);
    QVERIFY(!r.alarmRaised);

    r = monitor.evaluate(false);
    QCOMPARE(r.consecutiveNg, 3);
    QVERIFY(r.alarmRaised);
    QVERIFY(monitor.alarmLatched());

    // 闭锁：继续 NG 不重复触发
    for (int i = 0; i < 5; ++i) {
        r = monitor.evaluate(false);
        QVERIFY(r.evaluated);
        QVERIFY(!r.alarmRaised);
        QVERIFY(!r.alarmCleared);
        QCOMPARE(r.consecutiveNg, 4 + i);
    }
}

void ConsecutiveNgTest::okResetsAndAllowsRetrigger()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 2;
    ConsecutiveNgMonitor monitor(cfg);

    QVERIFY(!monitor.evaluate(false).alarmRaised);
    QVERIFY(monitor.evaluate(false).alarmRaised);

    ConsecutiveNgMonitor::Result r = monitor.evaluate(true);
    QVERIFY(r.evaluated);
    QVERIFY(r.alarmCleared);
    QCOMPARE(r.clearedAfter, 2);
    QCOMPARE(r.consecutiveNg, 0);
    QVERIFY(!monitor.alarmLatched());

    // 复位后再出现 OK：不重复报复位
    r = monitor.evaluate(true);
    QVERIFY(!r.alarmCleared);
    QCOMPARE(r.consecutiveNg, 0);

    // 再次连续 2 件 NG：重新触发
    QVERIFY(!monitor.evaluate(false).alarmRaised);
    r = monitor.evaluate(false);
    QVERIFY(r.alarmRaised);
    QCOMPARE(r.consecutiveNg, 2);
}

void ConsecutiveNgTest::stopOnAlarmRequestsStopOnlyOnRaise()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 2;
    cfg.stopOnAlarm = true;
    ConsecutiveNgMonitor monitor(cfg);

    QVERIFY(!monitor.evaluate(false).requestStop);
    ConsecutiveNgMonitor::Result r = monitor.evaluate(false);
    QVERIFY(r.alarmRaised);
    QVERIFY(r.requestStop);
    QVERIFY(r.text().contains(QStringLiteral("停止")));

    // 闭锁期间不再请求停止
    r = monitor.evaluate(false);
    QVERIFY(!r.alarmRaised);
    QVERIFY(!r.requestStop);

    // 复位后再次触发才重新请求停止
    QVERIFY(monitor.evaluate(true).alarmCleared);
    QVERIFY(!monitor.evaluate(false).requestStop);
    QVERIFY(monitor.evaluate(false).requestStop);
}

void ConsecutiveNgTest::configChangeResetsState()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 2;
    ConsecutiveNgMonitor monitor(cfg);
    monitor.evaluate(false);
    monitor.evaluate(false);
    QVERIFY(monitor.alarmLatched());
    QCOMPARE(monitor.consecutiveNg(), 2);

    // 调大阈值：旧计数/闭锁必须清掉，否则"改了不生效"
    cfg.threshold = 5;
    monitor.setConfig(cfg);
    QCOMPARE(monitor.consecutiveNg(), 0);
    QVERIFY(!monitor.alarmLatched());

    // 关闭再开启同样重置
    monitor.evaluate(false);
    cfg.enabled = false;
    monitor.setConfig(cfg);
    QCOMPARE(monitor.consecutiveNg(), 0);
    cfg.enabled = true;
    monitor.setConfig(cfg);
    QCOMPARE(monitor.consecutiveNg(), 0);

    monitor.reset();
    QCOMPARE(monitor.consecutiveNg(), 0);
    QVERIFY(!monitor.alarmLatched());
}

void ConsecutiveNgTest::invalidConfigDoesNotEvaluate()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 0;
    QVERIFY(!cfg.isValid());
    ConsecutiveNgMonitor monitor(cfg);
    const ConsecutiveNgMonitor::Result r = monitor.evaluate(false);
    QVERIFY(!r.evaluated);
    QVERIFY(!r.alarmRaised);
    QCOMPARE(monitor.consecutiveNg(), 0);
}

void ConsecutiveNgTest::textMentionsCounts()
{
    ConsecutiveNgMonitor::Config cfg;
    cfg.enabled = true;
    cfg.threshold = 3;
    ConsecutiveNgMonitor monitor(cfg);
    monitor.evaluate(false);
    monitor.evaluate(false);
    const ConsecutiveNgMonitor::Result r = monitor.evaluate(false);
    QVERIFY(r.alarmRaised);
    QVERIFY(r.text().contains(QStringLiteral("连续 3 件 NG")));
    QVERIFY(r.text().contains(QStringLiteral("阈值 3 件")));

    const ConsecutiveNgMonitor::Result cleared = monitor.evaluate(true);
    QVERIFY(cleared.alarmCleared);
    QVERIFY(cleared.text().contains(QStringLiteral("复位")));
    QVERIFY(cleared.text().contains(QStringLiteral("3")));
}

void ConsecutiveNgTest::configRoundTripAndGate()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QSettings settings(QDir(tmp.path()).filePath(QStringLiteral("ng.ini")), QSettings::IniFormat);
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto guard = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    // 默认关闭、阈值 3、不联动停止
    QVERIFY(!ReportAutoExport::consecutiveNgEnabled(&settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 3);
    QVERIFY(!ReportAutoExport::consecutiveNgStop(&settings));

    QVERIFY(ReportAutoExport::saveConsecutiveNg(true, 5, true, &settings));
    QVERIFY(ReportAutoExport::consecutiveNgEnabled(&settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 5);
    QVERIFY(ReportAutoExport::consecutiveNgStop(&settings));

    // 越界阈值拒绝保存且不改写原值
    QVERIFY(!ReportAutoExport::saveConsecutiveNg(true, 0, true, &settings));
    QVERIFY(!ReportAutoExport::saveConsecutiveNg(true, 10001, true, &settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 5);

    // 写闸 / Operator 角色拒绝写入
    session->setWritesBlocked(true);
    QVERIFY(!ReportAutoExport::saveConsecutiveNg(false, 2, false, &settings));
    QVERIFY(ReportAutoExport::consecutiveNgEnabled(&settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 5);
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY(!ReportAutoExport::saveConsecutiveNg(false, 2, false, &settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 5);
    session->logout();

    QVERIFY(ReportAutoExport::saveConsecutiveNg(false, 2, false, &settings));
    QVERIFY(!ReportAutoExport::consecutiveNgEnabled(&settings));
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(&settings), 2);
    QVERIFY(!ReportAutoExport::consecutiveNgStop(&settings));
}

void ConsecutiveNgTest::statisticsDialogControls()
{
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);

    StatisticsReportDialog dialog;
    auto *check = dialog.findChild<QCheckBox *>(QStringLiteral("consecutiveNgCheck"));
    auto *spin = dialog.findChild<QSpinBox *>(QStringLiteral("consecutiveNgSpin"));
    auto *stop = dialog.findChild<QCheckBox *>(QStringLiteral("consecutiveNgStopCheck"));
    QVERIFY(check && spin && stop);
    QVERIFY(!check->isChecked());
    QVERIFY(!spin->isEnabled());
    QVERIFY(!stop->isEnabled());
    QCOMPARE(spin->minimum(), 1);
    QCOMPARE(spin->maximum(), 10000);

    check->setChecked(true);
    QVERIFY(ReportAutoExport::consecutiveNgEnabled());
    QVERIFY(spin->isEnabled());
    QVERIFY(stop->isEnabled());

    spin->setValue(7);
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(), 7);

    stop->setChecked(true);
    QVERIFY(ReportAutoExport::consecutiveNgStop());

    // 操作员不可改：控件置灰，配置保持
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    StatisticsReportDialog operatorDialog;
    auto *opCheck = operatorDialog.findChild<QCheckBox *>(QStringLiteral("consecutiveNgCheck"));
    auto *opSpin = operatorDialog.findChild<QSpinBox *>(QStringLiteral("consecutiveNgSpin"));
    auto *opStop = operatorDialog.findChild<QCheckBox *>(QStringLiteral("consecutiveNgStopCheck"));
    QVERIFY(opCheck && opSpin && opStop);
    QVERIFY(!opCheck->isEnabled());
    QVERIFY(!opSpin->isEnabled());
    QVERIFY(!opStop->isEnabled());
    QVERIFY(ReportAutoExport::consecutiveNgEnabled());
    QCOMPARE(ReportAutoExport::consecutiveNgThreshold(), 7);
    QVERIFY(ReportAutoExport::consecutiveNgStop());
    session->logout();
}

QTEST_MAIN(ConsecutiveNgTest)
#include "consecutive_ng_test.moc"
