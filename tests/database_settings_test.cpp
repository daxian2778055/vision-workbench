// WS-12：数据库保留天数放进软件设置（默认 30 天、越界拒绝保存、非法配置显式报因、设置对话框接线）。
#include <QtTest>
#include <QDialog>
#include <QLabel>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>

#include "DatabaseSettings.h"
#include "MainWindow.h"
#include "SessionManager.h"

class DatabaseSettingsTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void cleanupTestCase();

    void defaultIsThirtyDays();
    void saveAndLoadRoundTrip();
    void saveRetainDaysRefusedByGateAndRole();
    void rejectsOutOfRangeValues();
    void invalidStoredValueReportsErrorWithoutRewriting();
    void settingsDialogRetainDaysControl();

private:
    QTemporaryDir m_settingsDir;
    MainWindow *m_window = nullptr;
};

void DatabaseSettingsTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("DatabaseSettingsTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("welcome/dontShow"), true);
    QSettings().sync();
}

void DatabaseSettingsTest::cleanup()
{
    if (m_window) {
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
    QSettings().remove(QStringLiteral("database"));
    QSettings().sync();
}

void DatabaseSettingsTest::cleanupTestCase()
{
}

void DatabaseSettingsTest::defaultIsThirtyDays()
{
    const DatabaseSettings::LoadResult r = DatabaseSettings::loadRetainDays();
    QVERIFY(r.valid());
    QCOMPARE(r.retainDays, 30);
    QVERIFY(!QSettings().contains(QStringLiteral("database/retainDays")));
}

void DatabaseSettingsTest::saveAndLoadRoundTrip()
{
    QString error;
    QVERIFY2(DatabaseSettings::saveRetainDays(90, &error), qPrintable(error));
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 90);
    const DatabaseSettings::LoadResult r = DatabaseSettings::loadRetainDays();
    QVERIFY(r.valid());
    QCOMPARE(r.retainDays, 90);
}

void DatabaseSettingsTest::saveRetainDaysRefusedByGateAndRole()
{
    // OP-083：数据库保留天数保存入口在写闸/Operator 下拒绝且不改本机配置。
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    QString error;
    QVERIFY2(DatabaseSettings::saveRetainDays(90, &error), qPrintable(error));
    QVERIFY(DatabaseSettings::configWriteRefusalReason().isEmpty());

    session->setWritesBlocked(true);
    QVERIFY(!DatabaseSettings::configWriteRefusalReason().isEmpty());
    QVERIFY2(!DatabaseSettings::saveRetainDays(45, &error), "写闸下仍能保存数据库保留天数");
    QVERIFY(!error.isEmpty());
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 90);
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = DatabaseSettings::configWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权修改数据库保留天数")), qPrintable(roleReason));
    QVERIFY2(!DatabaseSettings::saveRetainDays(45, &error), "Operator 仍能保存数据库保留天数");
    QVERIFY(error.contains(QStringLiteral("当前角色无权修改数据库保留天数")));
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 90);

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(DatabaseSettings::configWriteRefusalReason().isEmpty());
    QVERIFY2(DatabaseSettings::saveRetainDays(45, &error), qPrintable(error));
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 45);
    session->logout();
}

void DatabaseSettingsTest::rejectsOutOfRangeValues()
{
    QVERIFY(DatabaseSettings::saveRetainDays(90));
    const int badValues[] = {0, -1, 3651, 100000};
    for (int bad : badValues) {
        QString error;
        QVERIFY(!DatabaseSettings::saveRetainDays(bad, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 90);
    }
    QVERIFY(DatabaseSettings::saveRetainDays(DatabaseSettings::kMinRetainDays));
    QVERIFY(DatabaseSettings::saveRetainDays(DatabaseSettings::kMaxRetainDays));
}

void DatabaseSettingsTest::invalidStoredValueReportsErrorWithoutRewriting()
{
    const QVariant badValues[] = {QVariant(QStringLiteral("abc")), QVariant(0), QVariant(99999),
                                  QVariant(12.5)};
    for (const QVariant &bad : badValues) {
        QSettings().setValue(QStringLiteral("database/retainDays"), bad);
        QSettings().sync();
        const DatabaseSettings::LoadResult r = DatabaseSettings::loadRetainDays();
        QVERIFY(!r.valid());
        QVERIFY(!r.error.isEmpty());
        QCOMPARE(r.retainDays, 30);
        QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")), bad);
    }
}

void DatabaseSettingsTest::settingsDialogRetainDaysControl()
{
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);

    QDialog *dlg = m_window->createSoftwareSettingsDialog();
    QVERIFY(dlg);
    auto *spin = dlg->findChild<QSpinBox *>(QStringLiteral("databaseRetainDaysSpin"));
    auto *hint = dlg->findChild<QLabel *>(QStringLiteral("databaseRetainHintLabel"));
    QVERIFY(spin && hint);
    QCOMPARE(spin->value(), 30);
    QCOMPARE(spin->minimum(), DatabaseSettings::kMinRetainDays);
    QCOMPARE(spin->maximum(), DatabaseSettings::kMaxRetainDays);
    QVERIFY(spin->isEnabled());
    spin->setValue(90);
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toInt(), 90);
    delete dlg;

    QSettings().setValue(QStringLiteral("database/retainDays"), QStringLiteral("oops"));
    QSettings().sync();
    dlg = m_window->createSoftwareSettingsDialog();
    spin = dlg->findChild<QSpinBox *>(QStringLiteral("databaseRetainDaysSpin"));
    hint = dlg->findChild<QLabel *>(QStringLiteral("databaseRetainHintLabel"));
    QVERIFY(spin && hint);
    QCOMPARE(spin->value(), 30);
    QVERIFY(hint->text().contains(QStringLiteral("无效")));
    QCOMPARE(QSettings().value(QStringLiteral("database/retainDays")).toString(),
             QStringLiteral("oops"));
    delete dlg;

    SessionManager::instance()->login(QStringLiteral("operator-test"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    dlg = m_window->createSoftwareSettingsDialog();
    spin = dlg->findChild<QSpinBox *>(QStringLiteral("databaseRetainDaysSpin"));
    QVERIFY(spin);
    QVERIFY(!spin->isEnabled());
    delete dlg;
}

QTEST_MAIN(DatabaseSettingsTest)
#include "database_settings_test.moc"
