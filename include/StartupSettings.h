#pragma once

/// WS-04：软件设置 › 启动关闭设置（对齐 VisionMaster 4.4「软件通用设置 › 启动关闭设置」）。
///
/// 全部默认关闭；配置存本机 QSettings（startup/ 前缀），不随方案文件走。
/// 本项目比 VM 多两条限制：
///  1. 默认必须登录；「选择身份」只允许操作员，且只能由管理员在设置里开启（改参数仍需登录）。
///  2. 启动时存在未处理的崩溃恢复文件，或出厂默认口令仍在使用（或读不到）时，只加载、不自动运行，
///     并在界面说明原因。
///
/// 本单元只做配置读写、校验、方案密码保护、开机自启动命令/注册表与启动编排决策（无 GUI 依赖），
/// MainWindow 只负责把决策落到界面与执行器，便于 QtTest 无头覆盖。

#include <QString>
#include <QStringList>

namespace StartupSettings {

/// 启动状态（VM：不执行 / 静默执行 / 连续执行）
enum class StartupState {
    NoRun = 0,       ///< 不执行：只加载方案
    SilentOnce = 1,  ///< 静默执行：加载后单次运行一轮
    Continuous = 2,  ///< 连续执行：加载后连续运行
};

/// 启动关闭设置（全部默认关闭）
struct Config {
    bool autostartEnabled = false;       ///< 开机软件自启动
    int autostartDelaySec = 0;           ///< 延时启动秒数（0–600）
    bool autoLoadSpecific = false;       ///< 自动加载指定方案
    QString specificPath;                ///< 指定方案路径
    QString schemePasswordProtected;     ///< 方案密码（DPAPI 保护后的 Base64；空 = 未设置）
    bool autoLoadRecent = false;         ///< 自动加载最近打开方案（与指定方案互斥）
    StartupState startupState = StartupState::NoRun;  ///< 启动状态
    bool defaultRuntimeUi = false;       ///< 默认启动运行界面
    bool operatorIdentity = false;       ///< 自动加载后以操作员身份进入（免登录，仅管理员可开启）
};

/// 读取结果：config 总是带回当前值（便于设置窗回显）；valid=false 时 error 说明原因。
struct LoadResult {
    Config config;
    bool valid = true;
    QString error;
};

/// 读取本机配置。缺键取默认值（全部关闭）；非法/越界值判无效并给出原因（不静默改写）。
LoadResult loadConfig();

/// 校验配置；返回空串表示有效，否则返回可读原因。
QString validateConfig(const Config &cfg);

/// 保存配置。canEditOperatorIdentity=false（非管理员）时保留原有「选择身份」值，不覆盖。
/// 校验失败或写盘失败返回 false 并写 error。
bool saveConfig(const Config &cfg, bool canEditOperatorIdentity, QString *error);
/// 写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；空串 = 放行。
QString configWriteRefusalReason();

/// 方案密码保护/还原（Windows DPAPI，当前 Windows 用户）。
/// 空串表示「未设置」：protectPassword("") 返回 true 且 out 为空；unprotectPassword("") 返回 true 且 out 为空。
/// 非空输入保护/还原失败返回 false（不返回半截结果）。
bool protectPassword(const QString &plain, QString *protectedOut);
bool unprotectPassword(const QString &protectedText, QString *plainOut);

/// 解析自动加载路径：指定方案取 specificPath；最近打开取 recentFiles 第一条；都未开启返回空串。
QString resolveAutoLoadPath(const Config &cfg, const QStringList &recentFiles);

/// 开机自启动命令行：`"<exe>" --autostart --delay=<sec>`。
QString autostartCommand(const QString &exePath, int delaySec);

/// 从命令行解析 --autostart 与 --delay=N。返回是否带 --autostart；delaySec 输出延时秒数（0–600）。
bool parseAutostartArgs(const QStringList &args, int *delaySec);

/// 默认开机自启动注册表路径（HKCU\Software\Microsoft\Windows\CurrentVersion\Run）。
QString defaultAutostartRegistryPath();

/// 测试用：改写注册表路径（空串恢复默认）。
void setAutostartRegistryPathForTest(const QString &registryPath);

/// 写/删开机自启动注册表项（值名 VisionFlowPlatform）。失败返回 false 并写 error。
bool applyAutostartRegistry(bool enabled, const QString &exePath, int delaySec, QString *error);

/// 读取当前注册表项的命令行（空串 = 未登记）。
QString readAutostartRegistry();

/// 启动编排上下文（由 MainWindow 在启动时采集）
struct StartupContext {
    bool recoveryFileAtStartup = false;   ///< 启动时存在未处理的崩溃恢复文件
    bool recoveryRestored = false;        ///< 本次启动已从恢复文件恢复（内容已载入）
    bool factoryPasswordRetired = false;  ///< 出厂默认口令已停用（false = 仍在使用或读不到）
    QStringList recentFiles;              ///< 最近打开方案（最新在前）
    bool schemeExists = false;            ///< 解析出的自动加载方案文件存在
    bool schemeNeedsPassphrase = false;   ///< 该方案已加密
    bool loggedIn = false;                ///< 当前已有登录会话
    QString currentRole;                  ///< 当前角色
};

/// 启动编排决策（纯逻辑）
struct Plan {
    bool autoLoad = false;                ///< 是否自动加载方案
    QString loadPath;                     ///< 自动加载路径
    QString loadPassphrase;               ///< 自动加载口令（仅加密方案）
    bool autoRun = false;                 ///< 是否自动开始运行
    StartupState runState = StartupState::NoRun;  ///< 自动运行方式
    bool enterRuntimeUi = false;          ///< 启动后进入运行界面
    bool skipWelcome = false;             ///< 跳过欢迎页
    QString notice;                       ///< 界面说明（空 = 无需说明）
    bool noticeIsWarning = false;         ///< 说明是否为告警级
};

/// 登录前决策：是否免登录以操作员身份进入（仅管理员开启「选择身份」、配置了自动加载且方案存在）。
bool shouldSkipLoginAsOperator(const Config &cfg, const QString &invalidReason,
                               const QString &resolvedPath, bool schemeExists);

/// 启动编排决策：根据配置与上下文给出加载/运行/运行界面/说明。
Plan planStartup(const Config &cfg, const QString &invalidReason, const StartupContext &ctx);

} // namespace StartupSettings
