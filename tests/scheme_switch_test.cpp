// WS-07：方案自动切换表与全局触发“切换方案”（字符串校验/去重/DPAPI 口令/配置读写 + 真实 MainWindow 事务式切换）。
#include <QtTest>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>

#include "SchemeSwitchTable.h"
#include "StartupSettings.h"
#include "GlobalTriggerManager.h"
#include "CommunicationManager.h"
#include "CommResponseManager.h"
#include "MainWindow.h"
#include "FlowExecutor.h"
#include "FlowScene.h"
#include "SessionManager.h"
#include "AppDatabase.h"
#include "FactoryPasswordGuard.h"
#include "RecoveryStore.h"
#include "SchemePackage.h"
#include "ProjectManager.h"

class SchemeSwitchTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void cleanupTestCase();

    void commStringValidation();
    void validateRejectsDuplicatesAndEmpty();
    void saveLoadRoundTrip();
    void saveConfigRefusedByGateAndRole();
    void loadCorruptConfigReportsError();
    void findByCommStringCases();

    void mainWindowSwitchesSchemeOnCommString();
    void mainWindowUnknownStringKeepsScheme();
    void mainWindowCorruptSchemeKeepsScheme();
    void mainWindowWrongPasswordKeepsScheme();
    void mainWindowSwitchWhileRunning();
    void schemeSettingsDialogTable();

private:
    QString copyExampleTo(const QString &dirPath) const;
    QString makeEncryptedScheme(const QString &dirPath, const QString &passphrase) const;
    void resetSettings();

    QTemporaryDir m_settingsDir;
    QTemporaryDir m_recoveryDir;
    QTemporaryDir m_dbDir;
    MainWindow *m_window = nullptr;
};

void SchemeSwitchTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QVERIFY(m_recoveryDir.isValid());
    QVERIFY(m_dbDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("SchemeSwitchTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("welcome/dontShow"), true);
    QSettings().sync();
    qputenv("VFP_RECOVERY_DIR", m_recoveryDir.path().toLocal8Bit());

    const QString dbPath = m_dbDir.filePath(QStringLiteral("retired.db"));
    QVERIFY2(AppDatabase::instance()->initialize(dbPath), "数据库初始化失败");
    QString error;
    QVERIFY2(FactoryPasswordGuard::retireFactoryPassword(QStringLiteral("admin"),
                                                         QStringLiteral("NewPass123"),
                                                         QStringLiteral("NewPass123"), &error),
             qPrintable(error));
    QVERIFY(FactoryPasswordGuard::adminPasswordState() == AdminPasswordState::Retired);
}

void SchemeSwitchTest::cleanup()
{
    if (m_window) {
        // 用例失败时流程可能仍在跑：先停再关窗，避免关窗确认框把测试卡死。
        if (FlowExecutor *ex = m_window->activeExecutorForDiagnostics()) {
            ex->stopExecution();
            ex->wait(5000);
        }
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
    CommunicationManager::instance()->setResponseConfig(QJsonObject());
    GlobalTriggerManager::instance()->setSchemeSwitchConfig(SchemeSwitchTable::Config());
    resetSettings();
}

void SchemeSwitchTest::cleanupTestCase()
{
    qunsetenv("VFP_RECOVERY_DIR");
}

void SchemeSwitchTest::resetSettings()
{
    QSettings settings;
    settings.remove(QStringLiteral("schemeSwitch"));
    settings.remove(QStringLiteral("recentFiles"));
    settings.sync();
}

QString SchemeSwitchTest::copyExampleTo(const QString &dirPath) const
{
    const QString srcDir =
        QFileInfo(QStringLiteral(SRC_DIR), QStringLiteral("examples")).absoluteFilePath();
    QDir().mkpath(dirPath);
    const QStringList names = {QStringLiteral("opencv_basics.vfp"),
                               QStringLiteral("opencv_basics.pgm")};
    for (const QString &name : names) {
        const QString src = QDir(srcDir).filePath(name);
        const QString dst = QDir(dirPath).filePath(name);
        QFile::remove(dst);
        if (!QFile::copy(src, dst))
            return QString();
    }
    return QDir(dirPath).filePath(QStringLiteral("opencv_basics.vfp"));
}

QString SchemeSwitchTest::makeEncryptedScheme(const QString &dirPath,
                                              const QString &passphrase) const
{
    const QString plainPath = copyExampleTo(dirPath);
    if (plainPath.isEmpty())
        return QString();
    QFile in(plainPath);
    if (!in.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray raw = in.readAll();
    in.close();
    const QByteArray envelope = SchemePackage::exportScheme(raw, passphrase, false);
    const QString encPath = QDir(dirPath).filePath(QStringLiteral("encrypted.vfp"));
    QFile out(encPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    out.write(envelope);
    out.close();
    return encPath;
}

void SchemeSwitchTest::commStringValidation()
{
    QVERIFY(SchemeSwitchTable::isValidCommString(QStringLiteral("abc123")));
    QVERIFY(SchemeSwitchTable::isValidCommString(QStringLiteral("ABC")));
    QVERIFY(SchemeSwitchTable::isValidCommString(QStringLiteral("方案A1")));
    QVERIFY(SchemeSwitchTable::isValidCommString(QStringLiteral("切换方案")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QString()));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a-b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a_b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a.b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a/b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a,b")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("a\nb")));
    QVERIFY(!SchemeSwitchTable::isValidCommString(QStringLiteral("１２３")));
}

void SchemeSwitchTest::validateRejectsDuplicatesAndEmpty()
{
    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry a;
    a.path = QStringLiteral("C:/schemes/a.vfp");
    a.commString = QStringLiteral("A1");
    cfg.entries.append(a);
    QString error;
    QVERIFY2(SchemeSwitchTable::validate(cfg, &error), qPrintable(error));

    SchemeSwitchTable::Entry dup = a;
    dup.path = QStringLiteral("C:/schemes/b.vfp");
    cfg.entries.append(dup);
    QVERIFY(!SchemeSwitchTable::validate(cfg, &error));
    QVERIFY(error.contains(QStringLiteral("重复")));

    cfg.entries.removeLast();
    SchemeSwitchTable::Entry emptyPath = a;
    emptyPath.path.clear();
    emptyPath.commString = QStringLiteral("B2");
    cfg.entries.append(emptyPath);
    QVERIFY(!SchemeSwitchTable::validate(cfg, &error));
    QVERIFY(error.contains(QStringLiteral("路径为空")));

    cfg.entries.removeLast();
    SchemeSwitchTable::Entry emptyString = a;
    emptyString.commString.clear();
    cfg.entries.append(emptyString);
    QVERIFY(!SchemeSwitchTable::validate(cfg, &error));
    QVERIFY(error.contains(QStringLiteral("字符串为空")));

    cfg.entries.removeLast();
    SchemeSwitchTable::Entry badString = a;
    badString.commString = QStringLiteral("A-1");
    cfg.entries.append(badString);
    QVERIFY(!SchemeSwitchTable::validate(cfg, &error));
    QVERIFY(error.contains(QStringLiteral("不支持")));
}

void SchemeSwitchTest::saveLoadRoundTrip()
{
    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry a;
    a.path = QStringLiteral("C:/schemes/a.vfp");
    a.commString = QStringLiteral("方案A1");
    a.enabled = true;
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("Secret123"), &protectedText));
    a.passwordProtected = protectedText;
    cfg.entries.append(a);
    SchemeSwitchTable::Entry b;
    b.path = QStringLiteral("C:/schemes/b.vfp");
    b.commString = QStringLiteral("B2");
    b.enabled = false;
    cfg.entries.append(b);

    QString error;
    QVERIFY2(SchemeSwitchTable::saveConfig(cfg, &error), qPrintable(error));
    const QString stored = QSettings().value(QStringLiteral("schemeSwitch/entries")).toString();
    QVERIFY(!stored.contains(QStringLiteral("Secret123")));

    QString loadError;
    const SchemeSwitchTable::Config loaded = SchemeSwitchTable::loadConfig(&loadError);
    QVERIFY2(loadError.isEmpty(), qPrintable(loadError));
    QCOMPARE(loaded.entries.size(), 2);
    QCOMPARE(loaded.entries.at(0).path, a.path);
    QCOMPARE(loaded.entries.at(0).commString, a.commString);
    QCOMPARE(loaded.entries.at(0).passwordProtected, protectedText);
    QCOMPARE(loaded.entries.at(0).enabled, true);
    QCOMPARE(loaded.entries.at(1).commString, b.commString);
    QCOMPARE(loaded.entries.at(1).enabled, false);

    // 校验失败拒绝保存且不改写已存配置
    SchemeSwitchTable::Config bad = cfg;
    bad.entries[1].commString = a.commString;
    QVERIFY(!SchemeSwitchTable::saveConfig(bad, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.size(), 2);
}

void SchemeSwitchTest::saveConfigRefusedByGateAndRole()
{
    // OP-083：方案自动切换表保存入口在写闸/Operator 下拒绝且不改本机配置。
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry a;
    a.path = QStringLiteral("C:/schemes/a.vfp");
    a.commString = QStringLiteral("GUARDA1");
    cfg.entries.append(a);
    QString error;
    QVERIFY2(SchemeSwitchTable::saveConfig(cfg, &error), qPrintable(error));
    QVERIFY(SchemeSwitchTable::configWriteRefusalReason().isEmpty());

    SchemeSwitchTable::Config blocked = cfg;
    blocked.entries[0].commString = QStringLiteral("GUARDB2");
    session->setWritesBlocked(true);
    QVERIFY(!SchemeSwitchTable::configWriteRefusalReason().isEmpty());
    QVERIFY2(!SchemeSwitchTable::saveConfig(blocked, &error), "写闸下仍能保存方案自动切换配置");
    QVERIFY(!error.isEmpty());
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.value(0).commString, QStringLiteral("GUARDA1"));
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = SchemeSwitchTable::configWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权修改方案自动切换配置")), qPrintable(roleReason));
    QVERIFY2(!SchemeSwitchTable::saveConfig(blocked, &error), "Operator 仍能保存方案自动切换配置");
    QVERIFY(error.contains(QStringLiteral("当前角色无权修改方案自动切换配置")));
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.value(0).commString, QStringLiteral("GUARDA1"));

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(SchemeSwitchTable::configWriteRefusalReason().isEmpty());
    QVERIFY2(SchemeSwitchTable::saveConfig(blocked, &error), qPrintable(error));
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.value(0).commString, QStringLiteral("GUARDB2"));
    session->logout();
}

void SchemeSwitchTest::loadCorruptConfigReportsError()
{
    QSettings().setValue(QStringLiteral("schemeSwitch/entries"), QStringLiteral("not json"));
    QSettings().sync();
    QString error;
    SchemeSwitchTable::Config cfg = SchemeSwitchTable::loadConfig(&error);
    QVERIFY(cfg.entries.isEmpty());
    QVERIFY(!error.isEmpty());

    // 非法条目跳过并给原因；重复字符串只保留第一条
    const QByteArray json = QByteArrayLiteral(
        "[{\"path\":\"C:/a.vfp\",\"commString\":\"A1\",\"enabled\":true},"
        "{\"path\":\"C:/b.vfp\",\"commString\":\"A1\",\"enabled\":true},"
        "{\"path\":\"C:/c.vfp\",\"commString\":\"C-3\",\"enabled\":true},"
        "{\"path\":\"\",\"commString\":\"D4\",\"enabled\":true}]");
    QSettings().setValue(QStringLiteral("schemeSwitch/entries"), QString::fromUtf8(json));
    QSettings().sync();
    error.clear();
    cfg = SchemeSwitchTable::loadConfig(&error);
    QCOMPARE(cfg.entries.size(), 1);
    QCOMPARE(cfg.entries.at(0).commString, QStringLiteral("A1"));
    QVERIFY(error.contains(QStringLiteral("重复")));
    QVERIFY(error.contains(QStringLiteral("不合法")));
    QVERIFY(error.contains(QStringLiteral("路径为空")));
}

void SchemeSwitchTest::findByCommStringCases()
{
    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry a;
    a.path = QStringLiteral("C:/a.vfp");
    a.commString = QStringLiteral("SWITCH1");
    a.enabled = true;
    cfg.entries.append(a);
    SchemeSwitchTable::Entry b;
    b.path = QStringLiteral("C:/b.vfp");
    b.commString = QStringLiteral("SWITCH2");
    b.enabled = false;
    cfg.entries.append(b);

    const SchemeSwitchTable::Entry *hit = SchemeSwitchTable::findByCommString(cfg, QStringLiteral("SWITCH1"));
    QVERIFY(hit);
    QCOMPARE(hit->path, a.path);
    QVERIFY(!SchemeSwitchTable::findByCommString(cfg, QStringLiteral("SWITCH2")));   // 未启用
    QVERIFY(!SchemeSwitchTable::findByCommString(cfg, QStringLiteral("SWITCH")));    // 非前缀匹配
    QVERIFY(!SchemeSwitchTable::findByCommString(cfg, QStringLiteral("SWITCH10")));
    QVERIFY(!SchemeSwitchTable::findByCommString(cfg, QString()));
}

void SchemeSwitchTest::mainWindowSwitchesSchemeOnCommString()
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    const QString pathA = copyExampleTo(dirA.path());
    const QString pathB = copyExampleTo(dirB.path());
    QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->loadProjectFile(pathA));
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathA).absoluteFilePath());

    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry e;
    e.path = pathB;
    e.commString = QStringLiteral("SWITCHB");
    e.enabled = true;
    cfg.entries.append(e);
    QString error;
    QVERIFY2(SchemeSwitchTable::saveConfig(cfg, &error), qPrintable(error));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();

    // 配置“方案加载成功”通信响应：切换成功后沿用现有响应（不新增协议）
    QJsonObject resp;
    QJsonObject scheme;
    scheme[QStringLiteral("enabled")] = true;
    scheme[QStringLiteral("device")] = QStringLiteral("SWITCH_DEV");
    scheme[QStringLiteral("content")] = QStringLiteral("LOADED");
    scheme[QStringLiteral("delaySec")] = 0;
    resp[QStringLiteral("schemeLoad")] = scheme;
    CommunicationManager::instance()->setResponseConfig(resp);
    QSignalSpy sent(CommResponseManager::instance(), &CommResponseManager::responseSent);

    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("SWITCHB"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_window->lastSchemeSwitchResultForDiagnostics().isEmpty(), 15000);
    QVERIFY2(m_window->lastSchemeSwitchResultForDiagnostics().contains(QStringLiteral("成功")),
             qPrintable(m_window->lastSchemeSwitchResultForDiagnostics()));
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathB).absoluteFilePath());
    QVERIFY(sent.count() >= 1);
    QCOMPARE(sent.last().at(1).toByteArray(), QByteArrayLiteral("LOADED"));
}

void SchemeSwitchTest::mainWindowUnknownStringKeepsScheme()
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    const QString pathA = copyExampleTo(dirA.path());
    const QString pathB = copyExampleTo(dirB.path());
    QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->loadProjectFile(pathA));

    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry e;
    e.path = pathB;
    e.commString = QStringLiteral("SWITCHB");
    e.enabled = true;
    cfg.entries.append(e);
    QVERIFY(SchemeSwitchTable::saveConfig(cfg));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();

    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("UNKNOWN"));
    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("SWITCHB_EXTRA"));
    QTest::qWait(300);
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathA).absoluteFilePath());
    QVERIFY(m_window->lastSchemeSwitchResultForDiagnostics().isEmpty());
}

void SchemeSwitchTest::mainWindowCorruptSchemeKeepsScheme()
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    const QString pathA = copyExampleTo(dirA.path());
    QVERIFY(!pathA.isEmpty());
    const QString badPath = QDir(dirB.path()).filePath(QStringLiteral("bad.vfp"));
    {
        QFile f(badPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("this is not a valid scheme file");
    }

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->loadProjectFile(pathA));

    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry e;
    e.path = badPath;
    e.commString = QStringLiteral("BAD");
    e.enabled = true;
    cfg.entries.append(e);
    QVERIFY(SchemeSwitchTable::saveConfig(cfg));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();

    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("BAD"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_window->lastSchemeSwitchResultForDiagnostics().isEmpty(), 15000);
    QVERIFY2(m_window->lastSchemeSwitchResultForDiagnostics().contains(QStringLiteral("失败")),
             qPrintable(m_window->lastSchemeSwitchResultForDiagnostics()));
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathA).absoluteFilePath());
}

void SchemeSwitchTest::mainWindowWrongPasswordKeepsScheme()
{
    QTemporaryDir dirA;
    QTemporaryDir dirEnc;
    const QString pathA = copyExampleTo(dirA.path());
    const QString encPath = makeEncryptedScheme(dirEnc.path(), QStringLiteral("RightPass"));
    QVERIFY(!pathA.isEmpty() && !encPath.isEmpty());
    QVERIFY(ProjectManager::fileNeedsPassphrase(encPath));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->loadProjectFile(pathA));

    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry e;
    e.path = encPath;
    e.commString = QStringLiteral("ENC");
    e.enabled = true;
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("WrongPass"), &protectedText));
    e.passwordProtected = protectedText;
    cfg.entries.append(e);
    QVERIFY(SchemeSwitchTable::saveConfig(cfg));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();

    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("ENC"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_window->lastSchemeSwitchResultForDiagnostics().isEmpty(), 15000);
    QVERIFY2(m_window->lastSchemeSwitchResultForDiagnostics().contains(QStringLiteral("失败")),
             qPrintable(m_window->lastSchemeSwitchResultForDiagnostics()));
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathA).absoluteFilePath());

    // 口令正确：切换成功
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("RightPass"), &protectedText));
    cfg.entries[0].passwordProtected = protectedText;
    QVERIFY(SchemeSwitchTable::saveConfig(cfg));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();
    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("ENC"));
    QTRY_COMPARE_WITH_TIMEOUT(
        QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
        QFileInfo(encPath).absoluteFilePath(), 15000);
    QVERIFY2(m_window->lastSchemeSwitchResultForDiagnostics().contains(QStringLiteral("成功")),
             qPrintable(m_window->lastSchemeSwitchResultForDiagnostics()));
}

void SchemeSwitchTest::mainWindowSwitchWhileRunning()
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    const QString pathA = copyExampleTo(dirA.path());
    const QString pathB = copyExampleTo(dirB.path());
    QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->loadProjectFile(pathA));
    FlowExecutor *oldEx = m_window->activeExecutorForDiagnostics();
    QVERIFY(oldEx);
    QSignalSpy rounds(oldEx, &FlowExecutor::roundFinished);
    QCOMPARE(oldEx->startContinuousExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(rounds.count() >= 1, 20000);
    QVERIFY(oldEx->isRunning());

    SchemeSwitchTable::Config cfg;
    SchemeSwitchTable::Entry e;
    e.path = pathB;
    e.commString = QStringLiteral("SWITCHB");
    e.enabled = true;
    cfg.entries.append(e);
    QVERIFY(SchemeSwitchTable::saveConfig(cfg));
    GlobalTriggerManager::instance()->reloadSchemeSwitchConfig();

    emit CommunicationManager::instance()->dataReceived(QStringLiteral("SWITCH_DEV"),
                                                        QByteArrayLiteral("SWITCHB"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_window->lastSchemeSwitchResultForDiagnostics().isEmpty(), 20000);
    QVERIFY2(m_window->lastSchemeSwitchResultForDiagnostics().contains(QStringLiteral("成功")),
             qPrintable(m_window->lastSchemeSwitchResultForDiagnostics()));
    QCOMPARE(QFileInfo(m_window->currentSchemePathForDiagnostics()).absoluteFilePath(),
             QFileInfo(pathB).absoluteFilePath());
    QVERIFY(!oldEx->isRunning());
}

void SchemeSwitchTest::schemeSettingsDialogTable()
{
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);

    QTemporaryDir dir;
    const QString pathA = copyExampleTo(dir.path());
    QVERIFY(!pathA.isEmpty());

    QDialog *dlg = m_window->createSchemeSettingsDialog();
    QVERIFY(dlg);
    auto *table = dlg->findChild<QTableWidget *>(QStringLiteral("schemeSwitchTable"));
    auto *pathEdit = dlg->findChild<QLineEdit *>(QStringLiteral("schemeSwitchPathEdit"));
    auto *passwordEdit = dlg->findChild<QLineEdit *>(QStringLiteral("schemeSwitchPasswordEdit"));
    auto *stringEdit = dlg->findChild<QLineEdit *>(QStringLiteral("schemeSwitchStringEdit"));
    auto *enabledCheck = dlg->findChild<QCheckBox *>(QStringLiteral("schemeSwitchEnabledCheck"));
    auto *addBtn = dlg->findChild<QPushButton *>(QStringLiteral("schemeSwitchAddButton"));
    auto *removeBtn = dlg->findChild<QPushButton *>(QStringLiteral("schemeSwitchRemoveButton"));
    auto *errorLabel = dlg->findChild<QLabel *>(QStringLiteral("schemeSwitchErrorLabel"));
    QVERIFY(table && pathEdit && passwordEdit && stringEdit && enabledCheck && addBtn
            && removeBtn && errorLabel);
    QCOMPARE(table->rowCount(), 0);

    // 添加一条：口令加密保存，不落明文
    pathEdit->setText(pathA);
    passwordEdit->setText(QStringLiteral("Secret123"));
    stringEdit->setText(QStringLiteral("方案A1"));
    addBtn->click();
    QCOMPARE(table->rowCount(), 1);
    QVERIFY2(errorLabel->text().isEmpty(), qPrintable(errorLabel->text()));
    const SchemeSwitchTable::Config saved = SchemeSwitchTable::loadConfig();
    QCOMPARE(saved.entries.size(), 1);
    QCOMPARE(saved.entries.at(0).commString, QStringLiteral("方案A1"));
    QVERIFY(!saved.entries.at(0).passwordProtected.isEmpty());
    QVERIFY(!saved.entries.at(0).passwordProtected.contains(QStringLiteral("Secret123")));
    QString plain;
    QVERIFY(StartupSettings::unprotectPassword(saved.entries.at(0).passwordProtected, &plain));
    QCOMPARE(plain, QStringLiteral("Secret123"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("已设置"));

    // 重复字符串拒绝保存
    pathEdit->setText(pathA);
    stringEdit->setText(QStringLiteral("方案A1"));
    addBtn->click();
    QCOMPARE(table->rowCount(), 1);
    QVERIFY(errorLabel->text().contains(QStringLiteral("重复")));
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.size(), 1);

    // 非法字符拒绝保存
    stringEdit->setText(QStringLiteral("A-1"));
    addBtn->click();
    QVERIFY(errorLabel->text().contains(QStringLiteral("不支持")));
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.size(), 1);

    // 选中行回填；更新字符串（口令留空保留原值）
    table->selectRow(0);
    QCOMPARE(stringEdit->text(), QStringLiteral("方案A1"));
    QVERIFY(passwordEdit->text().isEmpty());
    stringEdit->setText(QStringLiteral("方案B2"));
    addBtn->click();
    QCOMPARE(table->rowCount(), 1);
    const SchemeSwitchTable::Config updated = SchemeSwitchTable::loadConfig();
    QCOMPARE(updated.entries.at(0).commString, QStringLiteral("方案B2"));
    QCOMPARE(updated.entries.at(0).passwordProtected, saved.entries.at(0).passwordProtected);

    // 删除
    table->selectRow(0);
    removeBtn->click();
    QCOMPARE(table->rowCount(), 0);
    QCOMPARE(SchemeSwitchTable::loadConfig().entries.size(), 0);
    delete dlg;

    // 操作员：不可编辑
    SessionManager::instance()->login(QStringLiteral("operator-test"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    dlg = m_window->createSchemeSettingsDialog();
    QVERIFY(!dlg->findChild<QLineEdit *>(QStringLiteral("schemeSwitchPathEdit"))->isEnabled());
    QVERIFY(!dlg->findChild<QPushButton *>(QStringLiteral("schemeSwitchAddButton"))->isEnabled());
    delete dlg;
}

QTEST_MAIN(SchemeSwitchTest)
#include "scheme_switch_test.moc"
