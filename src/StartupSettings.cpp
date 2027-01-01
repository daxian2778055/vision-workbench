#include "StartupSettings.h"
#include "SessionManager.h"

#include <QDir>
#include <QSettings>
#include <QVariant>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>

namespace {

const QString kAutostartValueName = QStringLiteral("VisionFlowPlatform");
QString g_autostartRegistryPath;   // 空 = 默认 HKCU Run

QString effectiveAutostartRegistryPath()
{
    return g_autostartRegistryPath.isEmpty() ? StartupSettings::defaultAutostartRegistryPath()
                                             : g_autostartRegistryPath;
}

bool readBoolKey(QSettings &settings, const QString &key, bool defaultValue, bool *ok)
{
    if (!settings.contains(key))
        return defaultValue;
    const QVariant value = settings.value(key);
    if (value.typeId() == QMetaType::Bool)
        return value.toBool();
    const QString text = value.toString().trimmed().toLower();
    if (text == QStringLiteral("true") || text == QStringLiteral("1"))
        return true;
    if (text == QStringLiteral("false") || text == QStringLiteral("0"))
        return false;
    if (ok)
        *ok = false;
    return defaultValue;
}

} // namespace

namespace StartupSettings {

LoadResult loadConfig()
{
    LoadResult result;
    Config &cfg = result.config;
    const auto fail = [&result](const QString &reason) {
        if (result.valid) {
            result.valid = false;
            result.error = reason;
        }
    };

    QSettings settings;
    bool ok = true;
    cfg.autostartEnabled =
        readBoolKey(settings, QStringLiteral("startup/autostartEnabled"), false, &ok);
    if (!ok)
        fail(QStringLiteral("启动关闭设置：开机自启动取值无效"));

    bool delayOk = false;
    const int delay =
        settings.value(QStringLiteral("startup/autostartDelaySec"), 0).toInt(&delayOk);
    if (!delayOk) {
        fail(QStringLiteral("启动关闭设置：延时启动取值无效"));
        cfg.autostartDelaySec = 0;
    } else {
        cfg.autostartDelaySec = delay;
    }

    ok = true;
    cfg.autoLoadSpecific =
        readBoolKey(settings, QStringLiteral("startup/autoLoadSpecific"), false, &ok);
    if (!ok)
        fail(QStringLiteral("启动关闭设置：自动加载指定方案取值无效"));
    cfg.specificPath = settings.value(QStringLiteral("startup/specificPath")).toString();
    cfg.schemePasswordProtected =
        settings.value(QStringLiteral("startup/schemePassword")).toString();

    ok = true;
    cfg.autoLoadRecent =
        readBoolKey(settings, QStringLiteral("startup/autoLoadRecent"), false, &ok);
    if (!ok)
        fail(QStringLiteral("启动关闭设置：自动加载最近打开方案取值无效"));

    bool stateOk = false;
    const int stateInt =
        settings.value(QStringLiteral("startup/startupState"), 0).toInt(&stateOk);
    if (!stateOk || stateInt < 0 || stateInt > 2) {
        fail(QStringLiteral("启动关闭设置：启动状态取值无效"));
        cfg.startupState = StartupState::NoRun;
    } else {
        cfg.startupState = static_cast<StartupState>(stateInt);
    }

    ok = true;
    cfg.defaultRuntimeUi =
        readBoolKey(settings, QStringLiteral("startup/defaultRuntimeUi"), false, &ok);
    if (!ok)
        fail(QStringLiteral("启动关闭设置：默认启动运行界面取值无效"));

    ok = true;
    cfg.operatorIdentity =
        readBoolKey(settings, QStringLiteral("startup/operatorIdentity"), false, &ok);
    if (!ok)
        fail(QStringLiteral("启动关闭设置：选择身份取值无效"));

    if (result.valid) {
        const QString reason = validateConfig(cfg);
        if (!reason.isEmpty())
            fail(reason);
    }
    return result;
}

QString validateConfig(const Config &cfg)
{
    if (cfg.autostartDelaySec < 0 || cfg.autostartDelaySec > 600)
        return QStringLiteral("延时启动须在 0–600 秒之间（当前 %1 秒）").arg(cfg.autostartDelaySec);
    if (cfg.autoLoadSpecific && cfg.autoLoadRecent)
        return QStringLiteral("自动加载指定方案与自动加载最近打开方案互斥，只能开启其中一个");
    const int stateInt = static_cast<int>(cfg.startupState);
    if (stateInt < 0 || stateInt > 2)
        return QStringLiteral("启动状态取值无效");
    return QString();
}

QString configWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改启动关闭设置（需要工程师或以上角色）");
    return QString();
}

bool saveConfig(const Config &cfg, bool canEditOperatorIdentity, QString *error)
{
    if (error)
        error->clear();
    const QString refusal = configWriteRefusalReason();
    if (!refusal.isEmpty()) {
        if (error)
            *error = refusal;
        return false;
    }
    const QString reason = validateConfig(cfg);
    if (!reason.isEmpty()) {
        if (error)
            *error = reason;
        return false;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("startup/autostartEnabled"), cfg.autostartEnabled);
    settings.setValue(QStringLiteral("startup/autostartDelaySec"), cfg.autostartDelaySec);
    settings.setValue(QStringLiteral("startup/autoLoadSpecific"), cfg.autoLoadSpecific);
    settings.setValue(QStringLiteral("startup/specificPath"), cfg.specificPath.trimmed());
    settings.setValue(QStringLiteral("startup/schemePassword"), cfg.schemePasswordProtected);
    settings.setValue(QStringLiteral("startup/autoLoadRecent"), cfg.autoLoadRecent);
    settings.setValue(QStringLiteral("startup/startupState"), static_cast<int>(cfg.startupState));
    settings.setValue(QStringLiteral("startup/defaultRuntimeUi"), cfg.defaultRuntimeUi);
    if (canEditOperatorIdentity)
        settings.setValue(QStringLiteral("startup/operatorIdentity"), cfg.operatorIdentity);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("启动关闭设置写入失败：本机配置不可写");
        return false;
    }
    return true;
}

bool protectPassword(const QString &plain, QString *protectedOut)
{
    if (protectedOut)
        protectedOut->clear();
    if (plain.isEmpty())
        return true;
    const QByteArray utf8 = plain.toUtf8();
    DATA_BLOB inBlob;
    inBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(utf8.constData()));
    inBlob.cbData = static_cast<DWORD>(utf8.size());
    DATA_BLOB outBlob;
    outBlob.pbData = nullptr;
    outBlob.cbData = 0;
    if (!CryptProtectData(&inBlob, L"VisionFlowPlatform.StartupSettings", nullptr, nullptr,
                          nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
        return false;
    const QByteArray raw(reinterpret_cast<const char *>(outBlob.pbData),
                         static_cast<int>(outBlob.cbData));
    LocalFree(outBlob.pbData);
    if (protectedOut)
        *protectedOut = QString::fromLatin1(raw.toBase64());
    return true;
}

bool unprotectPassword(const QString &protectedText, QString *plainOut)
{
    if (plainOut)
        plainOut->clear();
    if (protectedText.isEmpty())
        return true;
    const QByteArray raw = QByteArray::fromBase64(protectedText.toLatin1());
    if (raw.isEmpty())
        return false;
    DATA_BLOB inBlob;
    inBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(raw.constData()));
    inBlob.cbData = static_cast<DWORD>(raw.size());
    DATA_BLOB outBlob;
    outBlob.pbData = nullptr;
    outBlob.cbData = 0;
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
        return false;
    const QByteArray utf8(reinterpret_cast<const char *>(outBlob.pbData),
                          static_cast<int>(outBlob.cbData));
    LocalFree(outBlob.pbData);
    if (plainOut)
        *plainOut = QString::fromUtf8(utf8);
    return true;
}

QString resolveAutoLoadPath(const Config &cfg, const QStringList &recentFiles)
{
    if (cfg.autoLoadSpecific)
        return cfg.specificPath.trimmed();
    if (cfg.autoLoadRecent)
        return recentFiles.isEmpty() ? QString() : recentFiles.first();
    return QString();
}

QString autostartCommand(const QString &exePath, int delaySec)
{
    const QString exe = QDir::toNativeSeparators(exePath.trimmed());
    const int delay = qBound(0, delaySec, 600);
    return QStringLiteral("\"%1\" --autostart --delay=%2").arg(exe).arg(delay);
}

bool parseAutostartArgs(const QStringList &args, int *delaySec)
{
    if (delaySec)
        *delaySec = 0;
    bool autostart = false;
    for (int i = 0; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("--autostart")) {
            autostart = true;
        } else if (arg.startsWith(QStringLiteral("--delay="))) {
            bool ok = false;
            const int value = arg.mid(QStringLiteral("--delay=").size()).toInt(&ok);
            if (ok && value >= 0 && value <= 600 && delaySec)
                *delaySec = value;
        } else if (arg == QStringLiteral("--delay") && i + 1 < args.size()) {
            bool ok = false;
            const int value = args.at(i + 1).toInt(&ok);
            if (ok && value >= 0 && value <= 600 && delaySec)
                *delaySec = value;
        }
    }
    return autostart;
}

QString defaultAutostartRegistryPath()
{
    return QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
}

void setAutostartRegistryPathForTest(const QString &registryPath)
{
    g_autostartRegistryPath = registryPath;
}

bool applyAutostartRegistry(bool enabled, const QString &exePath, int delaySec, QString *error)
{
    if (error)
        error->clear();
    const QString refusal = configWriteRefusalReason();
    if (!refusal.isEmpty()) {
        if (error)
            *error = refusal;
        return false;
    }
    if (enabled && exePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("开机自启动缺少可执行文件路径");
        return false;
    }
    QSettings reg(effectiveAutostartRegistryPath(), QSettings::NativeFormat);
    if (enabled)
        reg.setValue(kAutostartValueName, autostartCommand(exePath, delaySec));
    else
        reg.remove(kAutostartValueName);
    reg.sync();
    if (reg.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("开机自启动注册表写入失败：%1")
                         .arg(effectiveAutostartRegistryPath());
        return false;
    }
    return true;
}

QString readAutostartRegistry()
{
    QSettings reg(effectiveAutostartRegistryPath(), QSettings::NativeFormat);
    return reg.value(kAutostartValueName).toString();
}

bool shouldSkipLoginAsOperator(const Config &cfg, const QString &invalidReason,
                               const QString &resolvedPath, bool schemeExists)
{
    if (!cfg.operatorIdentity)
        return false;
    if (!invalidReason.isEmpty())
        return false;
    if (!cfg.autoLoadSpecific && !cfg.autoLoadRecent)
        return false;
    return !resolvedPath.isEmpty() && schemeExists;
}

Plan planStartup(const Config &cfg, const QString &invalidReason, const StartupContext &ctx)
{
    Plan plan;
    const bool autoLoadConfigured = cfg.autoLoadSpecific || cfg.autoLoadRecent;
    plan.skipWelcome = autoLoadConfigured || cfg.defaultRuntimeUi;
    plan.enterRuntimeUi = cfg.defaultRuntimeUi;

    if (!invalidReason.isEmpty()) {
        plan.enterRuntimeUi = false;
        plan.notice = invalidReason;
        plan.noticeIsWarning = true;
        return plan;
    }
    if (!autoLoadConfigured)
        return plan;

    const QString path = resolveAutoLoadPath(cfg, ctx.recentFiles);
    if (path.isEmpty()) {
        plan.enterRuntimeUi = false;
        plan.notice = cfg.autoLoadRecent
                          ? QStringLiteral("自动加载最近打开方案：没有最近打开记录，已停在界面")
                          : QStringLiteral("自动加载指定方案：未设置载入路径，已停在界面");
        plan.noticeIsWarning = true;
        return plan;
    }
    if (!ctx.schemeExists) {
        plan.enterRuntimeUi = false;
        plan.notice = QStringLiteral("自动加载方案不存在：%1（已停在界面）")
                          .arg(QDir::toNativeSeparators(path));
        plan.noticeIsWarning = true;
        return plan;
    }
    if (ctx.schemeNeedsPassphrase) {
        if (cfg.schemePasswordProtected.isEmpty()) {
            plan.enterRuntimeUi = false;
            plan.notice = QStringLiteral("自动加载方案已加密，但未设置方案密码（已停在界面）");
            plan.noticeIsWarning = true;
            return plan;
        }
        QString plain;
        if (!unprotectPassword(cfg.schemePasswordProtected, &plain) || plain.isEmpty()) {
            plan.enterRuntimeUi = false;
            plan.notice = QStringLiteral(
                "自动加载方案已加密，但方案密码无法解密（可能更换了 Windows 用户），已停在界面");
            plan.noticeIsWarning = true;
            return plan;
        }
        plan.loadPassphrase = plain;
    }
    plan.autoLoad = true;
    plan.loadPath = path;

    if (ctx.recoveryFileAtStartup) {
        plan.enterRuntimeUi = false;
        plan.noticeIsWarning = true;
        if (ctx.recoveryRestored) {
            plan.autoLoad = false;
            plan.loadPath.clear();
            plan.loadPassphrase.clear();
            plan.notice = QStringLiteral(
                "检测到未处理的崩溃恢复文件：已恢复上次内容并停在界面，不自动加载方案、不自动运行");
        } else {
            plan.notice = QStringLiteral("检测到未处理的崩溃恢复文件：已只加载方案、不自动运行");
        }
        return plan;
    }
    if (!ctx.factoryPasswordRetired) {
        plan.enterRuntimeUi = false;
        plan.notice = QStringLiteral(
            "出厂默认口令仍在使用（或无法确认已修改）：已只加载方案、不自动运行，请先修改管理员口令");
        plan.noticeIsWarning = true;
        return plan;
    }
    if (cfg.startupState == StartupState::NoRun)
        return plan;
    if (!ctx.loggedIn) {
        plan.enterRuntimeUi = false;
        plan.notice = QStringLiteral("未登录：已只加载方案、不自动运行");
        plan.noticeIsWarning = true;
        return plan;
    }
    plan.autoRun = true;
    plan.runState = cfg.startupState;
    return plan;
}

} // namespace StartupSettings
