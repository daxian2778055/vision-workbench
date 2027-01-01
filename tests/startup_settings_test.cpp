// WS-04：软件设置 › 启动关闭设置（配置/校验/密码保护/自启动命令与注册表/启动编排 + 真实 MainWindow 启动路径）。
// 纯逻辑部分不建窗；MainWindow 部分用 uiSmoke 构造（跳过登录/改密模态框）并直接调用启动编排入口，
// 核对自动加载、启动状态（不执行/静默执行/连续执行）、默认运行界面、选择身份与四类「停在界面说明原因」。
#include <QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>

#include "StartupSettings.h"
#include "MainWindow.h"
#include "FlowExecutor.h"
#include "FlowScene.h"
#include "SessionManager.h"
#include "AppDatabase.h"
#include "FactoryPasswordGuard.h"
#include "RecoveryStore.h"
#include "SchemePackage.h"
#include "ProjectManager.h"
#include "NodeBase.h"

class StartupSettingsTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void cleanupTestCase();

    // 纯逻辑
    void defaultsAreAllOff();
    void saveAndLoadRoundTrip();
    void saveConfigRefusedByGateAndRole();
    void validateRejectsInvalidConfig();
    void operatorIdentityOnlyAdminCanChange();
    void passwordProtectionRoundTrip();
    void autostartCommandAndArgs();
    void autostartRegistryWriteReadRemove();
    void autostartRegistryRefusedByGateAndRole();
    void resolveAutoLoadPathCases();
    void planStartupCases();
    void shouldSkipLoginAsOperatorCases();

    // MainWindow 启动路径
    void mainWindowAutoLoadsSpecificSchemeSilentOnce();
    void mainWindowSilentOnceOnContinuousFlowRunsOneRound();
    void mainWindowAutoLoadsRecentSchemeNoRun();
    void mainWindowContinuousStartupLoops();
    void mainWindowEncryptedSchemeWithStoredPassword();
    void mainWindowWrongPasswordStopsWithNotice();
    void mainWindowMissingSchemeStopsWithNotice();
    void mainWindowRecoveryFileLoadsOnlyWithoutAutoRun();
    void mainWindowFactoryPasswordLoadsOnlyWithoutAutoRun();
    void mainWindowDefaultRuntimeUiEntersRuntimeMode();
    void mainWindowOperatorIdentitySkipsLogin();
    void settingsDialogStartupControls();

private:
    QString copyExampleTo(const QString &dirPath) const;
    QString makeEncryptedScheme(const QString &dirPath, const QString &passphrase) const;
    void resetStartupSettings();
    void resetRecoveryDir();

    QTemporaryDir m_settingsDir;
    QTemporaryDir m_recoveryDir;
    QTemporaryDir m_dbDir;
    QString m_retiredDbPath;
    MainWindow *m_window = nullptr;
};

void StartupSettingsTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QVERIFY(m_recoveryDir.isValid());
    QVERIFY(m_dbDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("StartupSettingsTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("welcome/dontShow"), true);
    QSettings().sync();
    qputenv("VFP_RECOVERY_DIR", m_recoveryDir.path().toLocal8Bit());
    StartupSettings::setAutostartRegistryPathForTest(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\VisionFlowPlatformTest\\Run"));

    // 独立临时库：先建出厂态（InUse），再退役成 Retired 供自动运行用例使用
    m_retiredDbPath = m_dbDir.filePath(QStringLiteral("retired.db"));
    QVERIFY2(AppDatabase::instance()->initialize(m_retiredDbPath), "数据库初始化失败");
    QString error;
    QVERIFY2(FactoryPasswordGuard::retireFactoryPassword(QStringLiteral("admin"),
                                                         QStringLiteral("NewPass123"),
                                                         QStringLiteral("NewPass123"), &error),
             qPrintable(error));
    QVERIFY(FactoryPasswordGuard::adminPasswordState() == AdminPasswordState::Retired);
}

void StartupSettingsTest::cleanup()
{
    if (m_window) {
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
    resetStartupSettings();
    resetRecoveryDir();
}

void StartupSettingsTest::cleanupTestCase()
{
    StartupSettings::setAutostartRegistryPathForTest(QString());
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\VisionFlowPlatformTest"),
                  QSettings::NativeFormat);
    reg.remove(QStringLiteral("Run"));
    reg.sync();
    qunsetenv("VFP_RECOVERY_DIR");
}

void StartupSettingsTest::resetStartupSettings()
{
    QSettings settings;
    settings.remove(QStringLiteral("startup"));
    settings.remove(QStringLiteral("recentFiles"));
    settings.sync();
}

void StartupSettingsTest::resetRecoveryDir()
{
    QDir dir(m_recoveryDir.path());
    const QStringList files = dir.entryList(QDir::Files);
    for (const QString &name : files)
        QFile::remove(dir.filePath(name));
}

QString StartupSettingsTest::copyExampleTo(const QString &dirPath) const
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

QString StartupSettingsTest::makeEncryptedScheme(const QString &dirPath,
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

void StartupSettingsTest::defaultsAreAllOff()
{
    resetStartupSettings();
    const StartupSettings::LoadResult loaded = StartupSettings::loadConfig();
    QVERIFY2(loaded.valid, qPrintable(loaded.error));
    QVERIFY(loaded.error.isEmpty());
    const StartupSettings::Config &c = loaded.config;
    QVERIFY(!c.autostartEnabled);
    QCOMPARE(c.autostartDelaySec, 0);
    QVERIFY(!c.autoLoadSpecific);
    QVERIFY(c.specificPath.isEmpty());
    QVERIFY(c.schemePasswordProtected.isEmpty());
    QVERIFY(!c.autoLoadRecent);
    QCOMPARE(c.startupState, StartupSettings::StartupState::NoRun);
    QVERIFY(!c.defaultRuntimeUi);
    QVERIFY(!c.operatorIdentity);
}

void StartupSettingsTest::saveAndLoadRoundTrip()
{
    resetStartupSettings();
    StartupSettings::Config cfg;
    cfg.autostartEnabled = true;
    cfg.autostartDelaySec = 15;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = QStringLiteral("  C:/schemes/a.vfp  ");
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("Secret123"), &protectedText));
    cfg.schemePasswordProtected = protectedText;
    cfg.startupState = StartupSettings::StartupState::Continuous;
    cfg.defaultRuntimeUi = true;
    cfg.operatorIdentity = true;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));
    const StartupSettings::LoadResult loaded = StartupSettings::loadConfig();
    QVERIFY2(loaded.valid, qPrintable(loaded.error));
    QVERIFY(loaded.config.autostartEnabled);
    QCOMPARE(loaded.config.autostartDelaySec, 15);
    QVERIFY(loaded.config.autoLoadSpecific);
    QCOMPARE(loaded.config.specificPath, QStringLiteral("C:/schemes/a.vfp"));
    QCOMPARE(loaded.config.schemePasswordProtected, protectedText);
    QVERIFY(!loaded.config.autoLoadRecent);
    QCOMPARE(loaded.config.startupState, StartupSettings::StartupState::Continuous);
    QVERIFY(loaded.config.defaultRuntimeUi);
    QVERIFY(loaded.config.operatorIdentity);
}

void StartupSettingsTest::saveConfigRefusedByGateAndRole()
{
    // OP-083：启动关闭设置保存入口在写闸/Operator 下拒绝且不改本机配置。
    resetStartupSettings();
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    StartupSettings::Config cfg;
    cfg.autostartDelaySec = 12;
    cfg.startupState = StartupSettings::StartupState::SilentOnce;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));
    QVERIFY(StartupSettings::configWriteRefusalReason().isEmpty());

    StartupSettings::Config blocked = cfg;
    blocked.autostartDelaySec = 34;
    session->setWritesBlocked(true);
    QVERIFY(!StartupSettings::configWriteRefusalReason().isEmpty());
    QVERIFY2(!StartupSettings::saveConfig(blocked, true, &error), "写闸下仍能保存启动关闭设置");
    QVERIFY(!error.isEmpty());
    QCOMPARE(StartupSettings::loadConfig().config.autostartDelaySec, 12);
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = StartupSettings::configWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权修改启动关闭设置")), qPrintable(roleReason));
    QVERIFY2(!StartupSettings::saveConfig(blocked, true, &error), "Operator 仍能保存启动关闭设置");
    QVERIFY(error.contains(QStringLiteral("当前角色无权修改启动关闭设置")));
    QCOMPARE(StartupSettings::loadConfig().config.autostartDelaySec, 12);

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(StartupSettings::configWriteRefusalReason().isEmpty());
    QVERIFY2(StartupSettings::saveConfig(blocked, false, &error), qPrintable(error));
    QCOMPARE(StartupSettings::loadConfig().config.autostartDelaySec, 34);
    session->logout();
}

void StartupSettingsTest::validateRejectsInvalidConfig()
{
    resetStartupSettings();
    StartupSettings::Config cfg;
    cfg.autostartDelaySec = -1;
    QVERIFY(!StartupSettings::validateConfig(cfg).isEmpty());
    cfg.autostartDelaySec = 601;
    QVERIFY(!StartupSettings::validateConfig(cfg).isEmpty());
    cfg.autostartDelaySec = 600;
    QVERIFY(StartupSettings::validateConfig(cfg).isEmpty());
    cfg.autoLoadSpecific = true;
    cfg.autoLoadRecent = true;
    cfg.specificPath = QStringLiteral("a.vfp");
    QVERIFY(!StartupSettings::validateConfig(cfg).isEmpty());
    QString error;
    QVERIFY(!StartupSettings::saveConfig(cfg, true, &error));
    QVERIFY(!error.isEmpty());
    const StartupSettings::LoadResult loaded = StartupSettings::loadConfig();
    QVERIFY(loaded.valid);
    QVERIFY(!loaded.config.autoLoadSpecific);
    QVERIFY(!loaded.config.autoLoadRecent);

    // 手改配置成互斥两项同时开：读取判无效并给原因（不静默选一个）
    QSettings().setValue(QStringLiteral("startup/autoLoadSpecific"), true);
    QSettings().setValue(QStringLiteral("startup/specificPath"), QStringLiteral("a.vfp"));
    QSettings().setValue(QStringLiteral("startup/autoLoadRecent"), true);
    const StartupSettings::LoadResult both = StartupSettings::loadConfig();
    QVERIFY(!both.valid);
    QVERIFY(both.error.contains(QStringLiteral("互斥")));

    resetStartupSettings();
    QSettings().setValue(QStringLiteral("startup/autostartDelaySec"), 999);
    QVERIFY(!StartupSettings::loadConfig().valid);

    resetStartupSettings();
    QSettings().setValue(QStringLiteral("startup/startupState"), 7);
    QVERIFY(!StartupSettings::loadConfig().valid);

    resetStartupSettings();
    QSettings().setValue(QStringLiteral("startup/startupState"), QStringLiteral("abc"));
    QVERIFY(!StartupSettings::loadConfig().valid);

    resetStartupSettings();
    QSettings().setValue(QStringLiteral("startup/autostartEnabled"), QStringLiteral("maybe"));
    QVERIFY(!StartupSettings::loadConfig().valid);
}

void StartupSettingsTest::operatorIdentityOnlyAdminCanChange()
{
    resetStartupSettings();
    StartupSettings::Config cfg;
    cfg.operatorIdentity = true;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));
    QVERIFY(StartupSettings::loadConfig().config.operatorIdentity);
    // 非管理员保存：保留原值 true，不被覆盖成 false
    cfg.operatorIdentity = false;
    QVERIFY2(StartupSettings::saveConfig(cfg, false, &error), qPrintable(error));
    QVERIFY(StartupSettings::loadConfig().config.operatorIdentity);
    // 管理员保存：可关闭
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));
    QVERIFY(!StartupSettings::loadConfig().config.operatorIdentity);
}

void StartupSettingsTest::passwordProtectionRoundTrip()
{
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QString(), &protectedText));
    QVERIFY(protectedText.isEmpty());
    QString plain;
    QVERIFY(StartupSettings::unprotectPassword(QString(), &plain));
    QVERIFY(plain.isEmpty());
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("Secret123"), &protectedText));
    QVERIFY(!protectedText.isEmpty());
    QVERIFY(!protectedText.contains(QStringLiteral("Secret123")));
    QVERIFY(StartupSettings::unprotectPassword(protectedText, &plain));
    QCOMPARE(plain, QStringLiteral("Secret123"));
    QVERIFY(!StartupSettings::unprotectPassword(QStringLiteral("not-base64!!!"), &plain));
    QVERIFY(!StartupSettings::unprotectPassword(QStringLiteral("QUJDREVGRw=="), &plain));
}

void StartupSettingsTest::autostartCommandAndArgs()
{
    const QString cmd = StartupSettings::autostartCommand(
        QStringLiteral("C:/Program Files/VisionFlowPlatform.exe"), 15);
    QVERIFY(cmd.startsWith(QStringLiteral("\"C:\\Program Files\\VisionFlowPlatform.exe\"")));
    QVERIFY(cmd.contains(QStringLiteral("--autostart")));
    QVERIFY(cmd.contains(QStringLiteral("--delay=15")));
    QVERIFY(StartupSettings::autostartCommand(QStringLiteral("C:/x.exe"), 999)
                .contains(QStringLiteral("--delay=600")));

    int delay = -1;
    QVERIFY(StartupSettings::parseAutostartArgs(
        {QStringLiteral("--autostart"), QStringLiteral("--delay=15")}, &delay));
    QCOMPARE(delay, 15);
    delay = -1;
    QVERIFY(StartupSettings::parseAutostartArgs(
        {QStringLiteral("--delay"), QStringLiteral("20"), QStringLiteral("--autostart")}, &delay));
    QCOMPARE(delay, 20);
    delay = -1;
    QVERIFY(!StartupSettings::parseAutostartArgs({QStringLiteral("--delay=5")}, &delay));
    QCOMPARE(delay, 5);
    delay = -1;
    QVERIFY(StartupSettings::parseAutostartArgs(
        {QStringLiteral("--autostart"), QStringLiteral("--delay=999")}, &delay));
    QCOMPARE(delay, 0);
}

void StartupSettingsTest::autostartRegistryWriteReadRemove()
{
    QString error;
    QVERIFY2(StartupSettings::applyAutostartRegistry(
                 true, QStringLiteral("C:/Apps/VisionFlowPlatform.exe"), 12, &error),
             qPrintable(error));
    const QString stored = StartupSettings::readAutostartRegistry();
    QVERIFY(stored.contains(QStringLiteral("--autostart")));
    QVERIFY(stored.contains(QStringLiteral("--delay=12")));
    QVERIFY(stored.contains(QStringLiteral("VisionFlowPlatform.exe")));
    QVERIFY2(StartupSettings::applyAutostartRegistry(false, QString(), 0, &error),
             qPrintable(error));
    QVERIFY(StartupSettings::readAutostartRegistry().isEmpty());
    // 缺可执行文件路径：拒绝并给原因
    QVERIFY(!StartupSettings::applyAutostartRegistry(true, QString(), 0, &error));
    QVERIFY(!error.isEmpty());
}

void StartupSettingsTest::autostartRegistryRefusedByGateAndRole()
{
    resetStartupSettings();
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    QString error;
    QVERIFY2(StartupSettings::applyAutostartRegistry(
                 true, QStringLiteral("C:/Apps/VisionFlowPlatform.exe"), 12, &error),
             qPrintable(error));
    QVERIFY(StartupSettings::readAutostartRegistry().contains(QStringLiteral("--delay=12")));

    session->setWritesBlocked(true);
    QVERIFY2(!StartupSettings::applyAutostartRegistry(false, QString(), 0, &error),
             "写闸下仍能改写开机自启动注册表");
    QVERIFY2(error.contains(QStringLiteral("出厂默认口令")), qPrintable(error));
    QVERIFY(StartupSettings::readAutostartRegistry().contains(QStringLiteral("--delay=12")));
    session->setWritesBlocked(false);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY2(!StartupSettings::applyAutostartRegistry(false, QString(), 0, &error),
             "Operator 仍能改写开机自启动注册表");
    QVERIFY2(error.contains(QStringLiteral("当前角色无权修改启动关闭设置")), qPrintable(error));
    QVERIFY(StartupSettings::readAutostartRegistry().contains(QStringLiteral("--delay=12")));

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY2(StartupSettings::applyAutostartRegistry(false, QString(), 0, &error), qPrintable(error));
    QVERIFY(StartupSettings::readAutostartRegistry().isEmpty());
    session->logout();
}

void StartupSettingsTest::resolveAutoLoadPathCases()
{
    StartupSettings::Config cfg;
    QVERIFY(StartupSettings::resolveAutoLoadPath(cfg, {QStringLiteral("a.vfp")}).isEmpty());
    cfg.autoLoadRecent = true;
    QCOMPARE(StartupSettings::resolveAutoLoadPath(
                 cfg, {QStringLiteral("a.vfp"), QStringLiteral("b.vfp")}),
             QStringLiteral("a.vfp"));
    QVERIFY(StartupSettings::resolveAutoLoadPath(cfg, QStringList()).isEmpty());
    cfg.autoLoadRecent = false;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = QStringLiteral("  C:/x.vfp ");
    QCOMPARE(StartupSettings::resolveAutoLoadPath(cfg, {QStringLiteral("a.vfp")}),
             QStringLiteral("C:/x.vfp"));
}

void StartupSettingsTest::planStartupCases()
{
    StartupSettings::Config cfg;
    StartupSettings::StartupContext ctx;
    ctx.loggedIn = true;
    ctx.currentRole = QStringLiteral("Engineer");
    ctx.factoryPasswordRetired = true;

    // 1) 全关：不加载不运行不说明，欢迎页照旧
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(!plan.enterRuntimeUi);
        QVERIFY(!plan.skipWelcome);
        QVERIFY(plan.notice.isEmpty());
    }
    // 2) 默认启动运行界面单独生效
    cfg.defaultRuntimeUi = true;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.enterRuntimeUi);
        QVERIFY(plan.skipWelcome);
        QVERIFY(!plan.autoLoad);
    }
    cfg.defaultRuntimeUi = false;
    // 3) 指定方案不存在
    cfg.autoLoadSpecific = true;
    cfg.specificPath = QStringLiteral("C:/no/such.vfp");
    ctx.schemeExists = false;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(plan.notice.contains(QStringLiteral("不存在")));
        QVERIFY(plan.noticeIsWarning);
        QVERIFY(plan.skipWelcome);
    }
    // 4) 最近打开为空
    cfg.autoLoadSpecific = false;
    cfg.autoLoadRecent = true;
    ctx.recentFiles.clear();
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(plan.notice.contains(QStringLiteral("没有最近打开记录")));
    }
    // 5) 最近打开有记录 → 加载第一条
    ctx.recentFiles = {QStringLiteral("C:/recent.vfp")};
    ctx.schemeExists = true;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoLoad);
        QCOMPARE(plan.loadPath, QStringLiteral("C:/recent.vfp"));
        QVERIFY(!plan.autoRun);
    }
    // 6) 加密方案：未设口令 / 口令解不开 / 口令正确
    ctx.schemeNeedsPassphrase = true;
    cfg.schemePasswordProtected.clear();
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(plan.notice.contains(QStringLiteral("未设置方案密码")));
    }
    cfg.schemePasswordProtected = QStringLiteral("not-a-dpapi-blob");
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(plan.notice.contains(QStringLiteral("无法解密")));
    }
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("Secret123"), &protectedText));
    cfg.schemePasswordProtected = protectedText;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoLoad);
        QCOMPARE(plan.loadPassphrase, QStringLiteral("Secret123"));
    }
    ctx.schemeNeedsPassphrase = false;
    cfg.schemePasswordProtected.clear();
    // 7) 启动状态：不执行 / 静默执行 / 连续执行
    cfg.startupState = StartupSettings::StartupState::NoRun;
    QVERIFY(!StartupSettings::planStartup(cfg, QString(), ctx).autoRun);
    cfg.startupState = StartupSettings::StartupState::SilentOnce;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoRun);
        QCOMPARE(plan.runState, StartupSettings::StartupState::SilentOnce);
    }
    cfg.startupState = StartupSettings::StartupState::Continuous;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoRun);
        QCOMPARE(plan.runState, StartupSettings::StartupState::Continuous);
    }
    // 8) 有恢复文件：只加载、不自动运行
    ctx.recoveryFileAtStartup = true;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(plan.notice.contains(QStringLiteral("崩溃恢复")));
        QVERIFY(!plan.enterRuntimeUi);
    }
    // 9) 已恢复：不自动加载覆盖恢复内容、不自动运行
    ctx.recoveryRestored = true;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(plan.notice.contains(QStringLiteral("已恢复上次内容")));
    }
    ctx.recoveryFileAtStartup = false;
    ctx.recoveryRestored = false;
    // 10) 出厂默认口令未停用：只加载、不自动运行
    ctx.factoryPasswordRetired = false;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(plan.notice.contains(QStringLiteral("出厂默认口令")));
    }
    ctx.factoryPasswordRetired = true;
    // 11) 未登录：不自动运行
    ctx.loggedIn = false;
    {
        const StartupSettings::Plan plan = StartupSettings::planStartup(cfg, QString(), ctx);
        QVERIFY(plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(plan.notice.contains(QStringLiteral("未登录")));
    }
    ctx.loggedIn = true;
    // 12) 配置无效：停在界面说明原因，不加载不运行
    {
        const StartupSettings::Plan plan =
            StartupSettings::planStartup(cfg, QStringLiteral("配置无效原因"), ctx);
        QVERIFY(!plan.autoLoad);
        QVERIFY(!plan.autoRun);
        QVERIFY(!plan.enterRuntimeUi);
        QCOMPARE(plan.notice, QStringLiteral("配置无效原因"));
    }
}

void StartupSettingsTest::shouldSkipLoginAsOperatorCases()
{
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = QStringLiteral("C:/a.vfp");
    QVERIFY(!StartupSettings::shouldSkipLoginAsOperator(cfg, QString(), cfg.specificPath, true));
    cfg.operatorIdentity = true;
    QVERIFY(StartupSettings::shouldSkipLoginAsOperator(cfg, QString(), cfg.specificPath, true));
    QVERIFY(!StartupSettings::shouldSkipLoginAsOperator(cfg, QStringLiteral("bad"),
                                                       cfg.specificPath, true));
    QVERIFY(!StartupSettings::shouldSkipLoginAsOperator(cfg, QString(), cfg.specificPath, false));
    QVERIFY(!StartupSettings::shouldSkipLoginAsOperator(cfg, QString(), QString(), true));
    cfg.autoLoadSpecific = false;
    QVERIFY(!StartupSettings::shouldSkipLoginAsOperator(cfg, QString(), cfg.specificPath, true));
}

void StartupSettingsTest::mainWindowAutoLoadsSpecificSchemeSilentOnce()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = schemePath;
    cfg.startupState = StartupSettings::StartupState::SilentOnce;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupNoticeForDiagnostics().isEmpty());
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    QVERIFY(ex->flowScene());
    QVERIFY(!ex->flowScene()->nodes().isEmpty());
    QVERIFY(ex->singleRoundSession());
    QVERIFY(m_window->startupAutoRanForDiagnostics());
    QTRY_VERIFY_WITH_TIMEOUT(rounds.count() >= 1, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 15000);
    QCOMPARE(rounds.count(), 1);   // 静默执行只跑一轮
}

void StartupSettingsTest::mainWindowSilentOnceOnContinuousFlowRunsOneRound()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString plainPath = copyExampleTo(schemeDir.path());
    QVERIFY(!plainPath.isEmpty());
    // 把示例流程改成连续模式（flowMode=0）：静默执行仍只跑一轮
    QFile in(plainPath);
    QVERIFY(in.open(QIODevice::ReadOnly));
    QJsonObject root = QJsonDocument::fromJson(in.readAll()).object();
    in.close();
    QJsonArray scenes = root.value(QStringLiteral("scenes")).toArray();
    QVERIFY(!scenes.isEmpty());
    QJsonObject scene = scenes.at(0).toObject();
    scene.insert(QStringLiteral("flowMode"), 0);
    scenes.replace(0, scene);
    root.insert(QStringLiteral("scenes"), scenes);
    const QString continuousPath = QDir(schemeDir.path()).filePath(QStringLiteral("continuous.vfp"));
    QFile out(continuousPath);
    QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
    out.write(QJsonDocument(root).toJson());
    out.close();

    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = continuousPath;
    cfg.startupState = StartupSettings::StartupState::SilentOnce;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupAutoRanForDiagnostics());
    QVERIFY(ex->singleRoundSession());
    QTRY_VERIFY_WITH_TIMEOUT(rounds.count() >= 1, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 15000);
    QCOMPARE(rounds.count(), 1);
}

void StartupSettingsTest::mainWindowAutoLoadsRecentSchemeNoRun()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    QSettings().setValue(QStringLiteral("recentFiles"), QStringList{schemePath});
    StartupSettings::Config cfg;
    cfg.autoLoadRecent = true;
    cfg.startupState = StartupSettings::StartupState::NoRun;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupNoticeForDiagnostics().isEmpty());
    QVERIFY(!m_window->startupAutoRanForDiagnostics());
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QVERIFY(!ex->isRunning());
    QVERIFY(ex->getState() != ExecutionState::Running);
    QVERIFY(!ex->singleRoundSession());
}

void StartupSettingsTest::mainWindowContinuousStartupLoops()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = schemePath;
    cfg.startupState = StartupSettings::StartupState::Continuous;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupAutoRanForDiagnostics());
    QVERIFY(ex->continuousOverrideSession());
    QTRY_VERIFY_WITH_TIMEOUT(rounds.count() >= 2, 20000);
    ex->stopExecution();
    QVERIFY(ex->wait(10000));
}

void StartupSettingsTest::mainWindowEncryptedSchemeWithStoredPassword()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString encPath = makeEncryptedScheme(schemeDir.path(), QStringLiteral("Secret123"));
    QVERIFY(!encPath.isEmpty());
    QVERIFY(ProjectManager::fileNeedsPassphrase(encPath));
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = encPath;
    cfg.startupState = StartupSettings::StartupState::NoRun;
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("Secret123"), &protectedText));
    cfg.schemePasswordProtected = protectedText;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupNoticeForDiagnostics().isEmpty());
}

void StartupSettingsTest::mainWindowWrongPasswordStopsWithNotice()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString encPath = makeEncryptedScheme(schemeDir.path(), QStringLiteral("Secret123"));
    QVERIFY(!encPath.isEmpty());
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = encPath;
    cfg.startupState = StartupSettings::StartupState::Continuous;
    QString protectedText;
    QVERIFY(StartupSettings::protectPassword(QStringLiteral("WrongPass"), &protectedText));
    cfg.schemePasswordProtected = protectedText;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY(!m_window->startupAutoLoadedForDiagnostics());
    QVERIFY(!m_window->startupAutoRanForDiagnostics());
    QVERIFY2(m_window->startupNoticeForDiagnostics().contains(QStringLiteral("口令错误或文件损坏")),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QVERIFY(!ex->isRunning());
}

void StartupSettingsTest::mainWindowMissingSchemeStopsWithNotice()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = QDir(schemeDir.path()).filePath(QStringLiteral("missing.vfp"));
    cfg.startupState = StartupSettings::StartupState::Continuous;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY(!m_window->startupAutoLoadedForDiagnostics());
    QVERIFY(!m_window->startupAutoRanForDiagnostics());
    QVERIFY2(m_window->startupNoticeForDiagnostics().contains(QStringLiteral("不存在")),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QVERIFY(!ex->isRunning());
}

void StartupSettingsTest::mainWindowRecoveryFileLoadsOnlyWithoutAutoRun()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    RecoveryStore store(m_recoveryDir.path());
    QJsonObject recoveryJson;
    recoveryJson.insert(QStringLiteral("schemes"), QJsonArray());
    QVERIFY(store.saveRecovery(recoveryJson, QStringLiteral("C:/old.vfp")));
    QVERIFY(store.info().exists);

    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = schemePath;
    cfg.startupState = StartupSettings::StartupState::Continuous;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(!m_window->startupAutoRanForDiagnostics());
    QVERIFY2(m_window->startupNoticeForDiagnostics().contains(QStringLiteral("崩溃恢复")),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QVERIFY(!ex->isRunning());
    // 未处理的恢复文件不能被自动加载顺手清掉
    QVERIFY(store.info().exists);
}

void StartupSettingsTest::mainWindowFactoryPasswordLoadsOnlyWithoutAutoRun()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    // 切到一份出厂口令仍在用的新库
    const QString freshDb = m_dbDir.filePath(QStringLiteral("factory.db"));
    QVERIFY(AppDatabase::instance()->initialize(freshDb));
    QVERIFY(FactoryPasswordGuard::adminPasswordState() == AdminPasswordState::InUse);

    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = schemePath;
    cfg.startupState = StartupSettings::StartupState::Continuous;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(!m_window->startupAutoRanForDiagnostics());
    QVERIFY2(m_window->startupNoticeForDiagnostics().contains(QStringLiteral("出厂默认口令")),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    FlowExecutor *ex = m_window->activeExecutorForDiagnostics();
    QVERIFY(ex);
    QVERIFY(!ex->isRunning());

    // 恢复退役库供后续用例使用
    QVERIFY(AppDatabase::instance()->initialize(m_retiredDbPath));
    QVERIFY(FactoryPasswordGuard::adminPasswordState() == AdminPasswordState::Retired);
}

void StartupSettingsTest::mainWindowDefaultRuntimeUiEntersRuntimeMode()
{
    StartupSettings::Config cfg;
    cfg.defaultRuntimeUi = true;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY(m_window->runtimeViewVisibleForDiagnostics());
    QVERIFY(m_window->startupNoticeForDiagnostics().isEmpty());
    QVERIFY(!m_window->startupAutoLoadedForDiagnostics());
}

void StartupSettingsTest::mainWindowOperatorIdentitySkipsLogin()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    const QString schemePath = copyExampleTo(schemeDir.path());
    QVERIFY(!schemePath.isEmpty());
    StartupSettings::Config cfg;
    cfg.autoLoadSpecific = true;
    cfg.specificPath = schemePath;
    cfg.startupState = StartupSettings::StartupState::NoRun;
    cfg.operatorIdentity = true;
    QString error;
    QVERIFY2(StartupSettings::saveConfig(cfg, true, &error), qPrintable(error));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCOMPARE(SessionManager::instance()->currentRole(), QStringLiteral("Operator"));
    QCOMPARE(SessionManager::instance()->currentUser(), QStringLiteral("操作员"));
    m_window->maybeShowWelcomeOnStartup();
    QVERIFY2(m_window->startupAutoLoadedForDiagnostics(),
             qPrintable(m_window->startupNoticeForDiagnostics()));
    QVERIFY(m_window->startupNoticeForDiagnostics().isEmpty());
}

void StartupSettingsTest::settingsDialogStartupControls()
{
    // 管理员会话：可改启动关闭设置与「选择身份」
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    SessionManager::instance()->login(QStringLiteral("admin-test"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);

    QDialog *dlg = m_window->createSoftwareSettingsDialog();
    QVERIFY(dlg);
    auto *autostartCheck = dlg->findChild<QCheckBox *>(QStringLiteral("startupAutostartCheck"));
    auto *autostartDelaySpin =
        dlg->findChild<QSpinBox *>(QStringLiteral("startupAutostartDelaySpin"));
    auto *specificCheck =
        dlg->findChild<QCheckBox *>(QStringLiteral("startupAutoLoadSpecificCheck"));
    auto *specificPathEdit =
        dlg->findChild<QLineEdit *>(QStringLiteral("startupSpecificPathEdit"));
    auto *specificPasswordEdit =
        dlg->findChild<QLineEdit *>(QStringLiteral("startupSchemePasswordEdit"));
    auto *recentCheck =
        dlg->findChild<QCheckBox *>(QStringLiteral("startupAutoLoadRecentCheck"));
    auto *stateCombo = dlg->findChild<QComboBox *>(QStringLiteral("startupStateCombo"));
    auto *defaultRuntimeCheck =
        dlg->findChild<QCheckBox *>(QStringLiteral("startupDefaultRuntimeUiCheck"));
    auto *operatorIdentityCheck =
        dlg->findChild<QCheckBox *>(QStringLiteral("startupOperatorIdentityCheck"));
    QVERIFY(autostartCheck && autostartDelaySpin && specificCheck && specificPathEdit
            && specificPasswordEdit && recentCheck && stateCombo && defaultRuntimeCheck
            && operatorIdentityCheck);
    QVERIFY(!autostartCheck->isChecked());
    QVERIFY(!autostartDelaySpin->isEnabled());
    QVERIFY(!specificCheck->isChecked());
    QVERIFY(!recentCheck->isChecked());
    QCOMPARE(stateCombo->currentIndex(), 0);
    QVERIFY(!defaultRuntimeCheck->isChecked());
    QVERIFY(!operatorIdentityCheck->isChecked());
    QVERIFY(operatorIdentityCheck->isEnabled());
    QVERIFY(autostartCheck->isEnabled());

    // 自动加载指定方案 + 路径 + 密码 + 启动状态 + 运行界面 + 选择身份
    specificCheck->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadSpecific")).toBool(), true);
    specificPathEdit->setText(QStringLiteral("C:/schemes/demo.vfp"));
    QMetaObject::invokeMethod(specificPathEdit, "editingFinished");
    QCOMPARE(QSettings().value(QStringLiteral("startup/specificPath")).toString(),
             QStringLiteral("C:/schemes/demo.vfp"));
    specificPasswordEdit->setText(QStringLiteral("Secret123"));
    QMetaObject::invokeMethod(specificPasswordEdit, "editingFinished");
    const QString stored = QSettings().value(QStringLiteral("startup/schemePassword")).toString();
    QVERIFY(!stored.isEmpty());
    QVERIFY(!stored.contains(QStringLiteral("Secret123")));
    QString plain;
    QVERIFY(StartupSettings::unprotectPassword(stored, &plain));
    QCOMPARE(plain, QStringLiteral("Secret123"));
    const int silentIdx =
        stateCombo->findData(static_cast<int>(StartupSettings::StartupState::SilentOnce));
    QVERIFY(silentIdx >= 0);
    stateCombo->setCurrentIndex(silentIdx);
    QCOMPARE(QSettings().value(QStringLiteral("startup/startupState")).toInt(), 1);
    defaultRuntimeCheck->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/defaultRuntimeUi")).toBool(), true);
    operatorIdentityCheck->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/operatorIdentity")).toBool(), true);

    // 互斥：勾选最近打开 → 指定方案自动取消；再勾回指定方案 → 最近打开取消
    recentCheck->setChecked(true);
    QVERIFY(!specificCheck->isChecked());
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadRecent")).toBool(), true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadSpecific")).toBool(), false);
    specificCheck->setChecked(true);
    QVERIFY(!recentCheck->isChecked());
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadSpecific")).toBool(), true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadRecent")).toBool(), false);

    // 开机自启动：写注册表（测试路径）+ 延时
    autostartCheck->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("startup/autostartEnabled")).toBool(), true);
    QVERIFY(autostartDelaySpin->isEnabled());
    QString regValue = StartupSettings::readAutostartRegistry();
    QVERIFY(regValue.contains(QStringLiteral("--autostart")));
    QVERIFY(regValue.contains(QStringLiteral("--delay=0")));
    autostartDelaySpin->setValue(15);
    QMetaObject::invokeMethod(autostartDelaySpin, "editingFinished");
    QCOMPARE(QSettings().value(QStringLiteral("startup/autostartDelaySec")).toInt(), 15);
    regValue = StartupSettings::readAutostartRegistry();
    QVERIFY(regValue.contains(QStringLiteral("--delay=15")));
    autostartCheck->setChecked(false);
    QVERIFY(StartupSettings::readAutostartRegistry().isEmpty());
    QVERIFY(!autostartDelaySpin->isEnabled());
    delete dlg;

    // 工程师会话：可改启动关闭设置，但「选择身份」不可改（保留管理员已开启的值）
    SessionManager::instance()->login(QStringLiteral("engineer-test"),
                                      QStringLiteral("Engineer"));
    SessionManager::instance()->setWritesBlocked(false);
    dlg = m_window->createSoftwareSettingsDialog();
    operatorIdentityCheck =
        dlg->findChild<QCheckBox *>(QStringLiteral("startupOperatorIdentityCheck"));
    QVERIFY(operatorIdentityCheck);
    QVERIFY(!operatorIdentityCheck->isEnabled());
    QVERIFY(operatorIdentityCheck->isChecked());
    specificCheck = dlg->findChild<QCheckBox *>(QStringLiteral("startupAutoLoadSpecificCheck"));
    QVERIFY(specificCheck->isEnabled());
    specificCheck->setChecked(false);
    QCOMPARE(QSettings().value(QStringLiteral("startup/autoLoadSpecific")).toBool(), false);
    QCOMPARE(QSettings().value(QStringLiteral("startup/operatorIdentity")).toBool(), true);
    delete dlg;

    // 操作员会话：启动关闭设置全部不可改
    SessionManager::instance()->login(QStringLiteral("operator-test"),
                                      QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    dlg = m_window->createSoftwareSettingsDialog();
    QVERIFY(!dlg->findChild<QCheckBox *>(QStringLiteral("startupAutostartCheck"))->isEnabled());
    QVERIFY(!dlg->findChild<QCheckBox *>(QStringLiteral("startupAutoLoadSpecificCheck"))
                 ->isEnabled());
    QVERIFY(!dlg->findChild<QCheckBox *>(QStringLiteral("startupOperatorIdentityCheck"))
                 ->isEnabled());
    QVERIFY(!dlg->findChild<QComboBox *>(QStringLiteral("startupStateCombo"))->isEnabled());
    delete dlg;
}

QTEST_MAIN(StartupSettingsTest)
#include "startup_settings_test.moc"
