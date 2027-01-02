// OP-083：角色/写闸对菜单写入入口的收口回归（Operator 与写闸开启时配置写入入口全部置灰，只读视图保留）。
#include <QtTest>
#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QMenu>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>

#include "MainWindow.h"
#include "FlowExecutor.h"
#include "SessionManager.h"

namespace {

QAction *actionByName(QObject *root, const char *name)
{
    return root->findChild<QAction *>(QString::fromLatin1(name));
}

QMenu *menuByName(QObject *root, const char *name)
{
    return root->findChild<QMenu *>(QString::fromLatin1(name));
}

} // namespace

class PermissionMenuTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();

    void operatorRoleDisablesWriteEntries();
    void adminWithWriteGateDisablesWriteEntries();
    void adminWithoutGateEnablesWriteEntries();
    void loggedOutDisablesWriteEntries();
    void readOnlyViewsStayEnabledForOperator();
    void softwareSettingsOperationalWritesFollowRoleAndGate();
    void planDrivenMenuToggleFollowsRoleAndGate();

private:
    void ensureWindow();
    void checkWriteEntriesDisabled(const char *context);
    void checkWriteEntriesEnabled(const char *context);

    QTemporaryDir m_settingsDir;
    MainWindow *m_window = nullptr;
};

void PermissionMenuTest::initTestCase()
{
    QVERIFY(m_settingsDir.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("PermissionMenuTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    QSettings().clear();
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("welcome/dontShow"), true);
    QSettings().setValue(QStringLiteral("flow/resourceDiagnosticMode"), false);
    QSettings().sync();
}

void PermissionMenuTest::cleanup()
{
    if (m_window) {
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
    SessionManager::instance()->setWritesBlocked(false);
}

void PermissionMenuTest::ensureWindow()
{
    if (m_window)
        return;
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
}

void PermissionMenuTest::checkWriteEntriesDisabled(const char *context)
{
    const char *writeActions[] = {
        "actionSave", "actionLoad", "actionNew", "actionOpenScheme", "actionSaveAs",
        "actionExportEncrypted", "actionImportFlow", "actionOpenExample", "actionCodeExport",
        "actionReplayInspectionJsonl", "actionRecipeManager", "actionUserManagement",
        "actionAcquisitionStrategy", "confirmScriptAct", "packModelsAct",
        "actionResourceDiagnosticMode", "actionPlanDrivenExecution",
        "actionCommDevice", "actionCommReceiveEvent", "actionCommSendEvent", "actionCommHeartbeat"
    };
    for (const char *name : writeActions) {
        QAction *a = actionByName(m_window, name);
        QVERIFY2(a, name);
        QVERIFY2(!a->isEnabled(),
                 qPrintable(QStringLiteral("%1: %2 应被禁用")
                                .arg(QString::fromLatin1(context), QString::fromLatin1(name))));
    }
    const char *writeMenus[] = { "menuEdit", "menuCommunication", "menuComputeBackend", "recentFilesMenu" };
    for (const char *name : writeMenus) {
        QMenu *m = menuByName(m_window, name);
        QVERIFY2(m, name);
        QVERIFY2(!m->isEnabled(),
                 qPrintable(QStringLiteral("%1: %2 应被禁用")
                                .arg(QString::fromLatin1(context), QString::fromLatin1(name))));
    }
}

void PermissionMenuTest::checkWriteEntriesEnabled(const char *context)
{
    const char *writeActions[] = {
        "actionSave", "actionLoad", "actionNew", "actionOpenScheme", "actionSaveAs",
        "actionExportEncrypted", "actionImportFlow", "actionCodeExport",
        "actionReplayInspectionJsonl", "actionRecipeManager", "actionUserManagement",
        "actionAcquisitionStrategy", "confirmScriptAct", "packModelsAct",
        "actionResourceDiagnosticMode", "actionPlanDrivenExecution",
        "actionCommDevice", "actionCommReceiveEvent", "actionCommSendEvent", "actionCommHeartbeat"
    };
    for (const char *name : writeActions) {
        QAction *a = actionByName(m_window, name);
        QVERIFY2(a, name);
        QVERIFY2(a->isEnabled(),
                 qPrintable(QStringLiteral("%1: %2 应可用")
                                .arg(QString::fromLatin1(context), QString::fromLatin1(name))));
    }
    const char *writeMenus[] = { "menuEdit", "menuCommunication", "menuComputeBackend", "recentFilesMenu" };
    for (const char *name : writeMenus) {
        QMenu *m = menuByName(m_window, name);
        QVERIFY2(m, name);
        QVERIFY2(m->isEnabled(),
                 qPrintable(QStringLiteral("%1: %2 应可用")
                                .arg(QString::fromLatin1(context), QString::fromLatin1(name))));
    }
    // 打开示例是否可用取决于安装目录是否有示例方案：与 bundledExamplePath 口径一致
    QAction *openExample = actionByName(m_window, "actionOpenExample");
    QVERIFY(openExample);
    QCOMPARE(openExample->isEnabled(), !m_window->bundledExamplePath().isEmpty());
}

void PermissionMenuTest::operatorRoleDisablesWriteEntries()
{
    ensureWindow();
    SessionManager::instance()->login(QStringLiteral("operator-ui"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    checkWriteEntriesDisabled("Operator");
}

void PermissionMenuTest::adminWithWriteGateDisablesWriteEntries()
{
    ensureWindow();
    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(true);
    m_window->applyPermissionRestrictions();
    checkWriteEntriesDisabled("Admin+写闸");
}

void PermissionMenuTest::adminWithoutGateEnablesWriteEntries()
{
    ensureWindow();
    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    checkWriteEntriesEnabled("Admin");
}

void PermissionMenuTest::loggedOutDisablesWriteEntries()
{
    ensureWindow();
    SessionManager::instance()->logout();
    m_window->applyPermissionRestrictions();
    const char *writeActions[] = {
        "actionSave", "actionLoad", "actionNew", "actionOpenScheme", "actionSaveAs",
        "actionExportEncrypted", "actionImportFlow", "actionOpenExample", "actionCodeExport",
        "actionReplayInspectionJsonl", "actionRecipeManager", "actionUserManagement",
        "actionAcquisitionStrategy", "confirmScriptAct", "packModelsAct",
        "actionResourceDiagnosticMode", "actionPlanDrivenExecution",
        "actionCommDevice", "actionCommReceiveEvent", "actionCommSendEvent", "actionCommHeartbeat",
        "actionCommMonitor"
    };
    for (const char *name : writeActions) {
        QAction *a = actionByName(m_window, name);
        QVERIFY2(a, name);
        QVERIFY2(!a->isEnabled(),
                 qPrintable(QStringLiteral("未登录: %1 应被禁用").arg(QString::fromLatin1(name))));
    }
    const char *writeMenus[] = { "menuEdit", "menuCommunication", "menuComputeBackend", "recentFilesMenu" };
    for (const char *name : writeMenus) {
        QMenu *m = menuByName(m_window, name);
        QVERIFY2(m, name);
        QVERIFY2(!m->isEnabled(),
                 qPrintable(QStringLiteral("未登录: %1 应被禁用").arg(QString::fromLatin1(name))));
    }
}

void PermissionMenuTest::readOnlyViewsStayEnabledForOperator()
{
    ensureWindow();
    SessionManager::instance()->login(QStringLiteral("operator-ui"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    // 只读视图不因角色/写闸置灰：通讯监视、报表、操作日志、统计报表
    const char *readOnlyActions[] = { "actionCommMonitor", "actionReport", "actionOperationLog",
                                      "actionStatisticsReport" };
    for (const char *name : readOnlyActions) {
        QAction *a = actionByName(m_window, name);
        QVERIFY2(a, name);
        QVERIFY2(a->isEnabled(),
                 qPrintable(QStringLiteral("Operator: 只读入口 %1 应保持可用")
                                .arg(QString::fromLatin1(name))));
    }
}

void PermissionMenuTest::softwareSettingsOperationalWritesFollowRoleAndGate()
{
    ensureWindow();
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("flow/resourceDiagnosticMode"), false);
    QSettings().sync();

    auto verifyReadOnly = [&](const char *role) {
        QScopedPointer<QDialog> dlg(m_window->createSoftwareSettingsDialog());
        QVERIFY2(dlg, role);
        auto *autoSave = dlg->findChild<QSpinBox *>(QStringLiteral("softwareAutoSaveSpin"));
        auto *promptStart =
            dlg->findChild<QCheckBox *>(QStringLiteral("softwareRecoveryPromptStartupCheck"));
        auto *promptClose =
            dlg->findChild<QCheckBox *>(QStringLiteral("softwareRecoveryPromptCloseCheck"));
        auto *diag =
            dlg->findChild<QCheckBox *>(QStringLiteral("softwareResourceDiagnosticCheck"));
        QVERIFY2(autoSave && promptStart && promptClose && diag, role);
        QVERIFY2(!autoSave->isEnabled(), role);
        QVERIFY2(!promptStart->isEnabled(), role);
        QVERIFY2(!promptClose->isEnabled(), role);
        QVERIFY2(!diag->isEnabled(), role);

        autoSave->blockSignals(false);
        autoSave->setValue(77);
        QCOMPARE(QSettings().value(QStringLiteral("recovery/autoSaveIntervalSec")).toInt(), 0);
        QCOMPARE(autoSave->value(), 0);
        promptStart->blockSignals(false);
        promptStart->setChecked(true);
        QCOMPARE(QSettings().value(QStringLiteral("recovery/promptOnStartup")).toBool(), false);
        QVERIFY(!promptStart->isChecked());
        promptClose->blockSignals(false);
        promptClose->setChecked(true);
        QCOMPARE(QSettings().value(QStringLiteral("recovery/promptOnClose")).toBool(), false);
        QVERIFY(!promptClose->isChecked());
        diag->blockSignals(false);
        diag->setChecked(true);
        QCOMPARE(QSettings().value(QStringLiteral("flow/resourceDiagnosticMode")).toBool(), false);
        QVERIFY(!diag->isChecked());

        QAction *diagAct = actionByName(m_window, "actionResourceDiagnosticMode");
        QVERIFY(diagAct);
        QVERIFY2(!diagAct->isEnabled(), role);
        diagAct->setChecked(true);
        QVERIFY(!diagAct->isChecked());
        QCOMPARE(QSettings().value(QStringLiteral("flow/resourceDiagnosticMode")).toBool(), false);
    };

    SessionManager::instance()->login(QStringLiteral("operator-ui"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    verifyReadOnly("Operator");

    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(true);
    m_window->applyPermissionRestrictions();
    verifyReadOnly("Admin+写闸");

    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    QScopedPointer<QDialog> dlg(m_window->createSoftwareSettingsDialog());
    QVERIFY(dlg);
    auto *autoSave = dlg->findChild<QSpinBox *>(QStringLiteral("softwareAutoSaveSpin"));
    auto *promptStart =
        dlg->findChild<QCheckBox *>(QStringLiteral("softwareRecoveryPromptStartupCheck"));
    auto *promptClose =
        dlg->findChild<QCheckBox *>(QStringLiteral("softwareRecoveryPromptCloseCheck"));
    auto *diag = dlg->findChild<QCheckBox *>(QStringLiteral("softwareResourceDiagnosticCheck"));
    QVERIFY(autoSave && promptStart && promptClose && diag);
    QVERIFY(autoSave->isEnabled());
    QVERIFY(promptStart->isEnabled());
    QVERIFY(promptClose->isEnabled());
    QVERIFY(diag->isEnabled());
    autoSave->setValue(45);
    QCOMPARE(QSettings().value(QStringLiteral("recovery/autoSaveIntervalSec")).toInt(), 45);
    promptStart->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("recovery/promptOnStartup")).toBool(), true);
    promptClose->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("recovery/promptOnClose")).toBool(), true);
    diag->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("flow/resourceDiagnosticMode")).toBool(), true);
    QAction *diagAct = actionByName(m_window, "actionResourceDiagnosticMode");
    QVERIFY(diagAct && diagAct->isEnabled());
    QVERIFY(!diagAct->isChecked());
    diagAct->setChecked(true);
    QCOMPARE(QSettings().value(QStringLiteral("flow/resourceDiagnosticMode")).toBool(), true);
    diagAct->setChecked(false);
    QCOMPARE(QSettings().value(QStringLiteral("flow/resourceDiagnosticMode")).toBool(), false);
    diag->setChecked(false);
    autoSave->setValue(0);
    promptStart->setChecked(false);
    promptClose->setChecked(false);
    QSettings().sync();
}

void PermissionMenuTest::planDrivenMenuToggleFollowsRoleAndGate()
{
    ensureWindow();
    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    QSettings().sync();
    QAction *act = actionByName(m_window, "actionPlanDrivenExecution");
    QVERIFY(act);

    auto verifyRefused = [&](const char *role) {
        QVERIFY2(!act->isEnabled(), role);
        QVERIFY2(!m_window->planDrivenActionCheckedForDiagnostics(), role);
        act->setChecked(true);
        QVERIFY2(!act->isChecked(), role);
        QVERIFY2(!m_window->planDrivenActionCheckedForDiagnostics(), role);
        QCOMPARE(QSettings().value(QStringLiteral("flow/planDriven")).toBool(), false);
        for (FlowExecutor *ex : m_window->registeredExecutorsForDiagnostics())
            QVERIFY2(!ex->planDrivenEnabled(), role);
    };

    SessionManager::instance()->login(QStringLiteral("operator-ui"), QStringLiteral("Operator"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    verifyRefused("Operator");

    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(true);
    m_window->applyPermissionRestrictions();
    verifyRefused("Admin+写闸");

    SessionManager::instance()->login(QStringLiteral("admin-ui"), QStringLiteral("Admin"));
    SessionManager::instance()->setWritesBlocked(false);
    m_window->applyPermissionRestrictions();
    QVERIFY(act->isEnabled());
    act->setChecked(true);
    QVERIFY(act->isChecked());
    QVERIFY(m_window->planDrivenActionCheckedForDiagnostics());
    QCOMPARE(QSettings().value(QStringLiteral("flow/planDriven")).toBool(), true);
    for (FlowExecutor *ex : m_window->registeredExecutorsForDiagnostics())
        QVERIFY(ex->planDrivenEnabled());
    act->setChecked(false);
    QVERIFY(!act->isChecked());
    QCOMPARE(QSettings().value(QStringLiteral("flow/planDriven")).toBool(), false);
    for (FlowExecutor *ex : m_window->registeredExecutorsForDiagnostics())
        QVERIFY(!ex->planDrivenEnabled());
    QSettings().sync();
}

QTEST_MAIN(PermissionMenuTest)
#include "permission_menu_test.moc"
