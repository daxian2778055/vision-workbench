#pragma once

#include <QString>
#include <QStringList>
#include <QProcessEnvironment>
#include <QMutex>
#include <QSet>
#include <atomic>   // m_requireConfirmation（2026-10-25：运行期可翻转，跨线程读）
#include <functional>

class QProcess;

/// ScriptNode 任意代码执行安全策略
///
/// ScriptNode 通过 QProcess 以当前用户完整权限启动 python/lua 解释器执行任意脚本，
/// 属于高危能力。本策略提供一层可配置的安全护栏：
///   - 总开关（enabled）：一键禁用所有脚本执行
///   - 语言白名单（allowedLanguages）：仅允许受控语言
///   - 解释器隔离（isolatedPython）：Python 以 -I -E 隔离模式运行（忽略用户 site / 环境变量）
///   - 环境清理（stripEnvironment）：剥离可注入解释器的危险环境变量
///   - 执行超时（maxExecutionMs）：防止脚本挂死（沿用既有 30s 上限）
///   - 管理员降权（blockWhenElevated）：以管理员身份运行时拒绝执行（默认拒绝，可在脚本节点面板关闭）
///   - 审计日志（auditLogEnabled）：记录每次执行的脚本哈希、语言、允许/拒绝原因，便于溯源
///   - 交互确认（requireConfirmation）：执行前向用户弹窗确认（174 行拍板默认开启——
///     会话内同「语言+内容」的脚本首次执行前确认一次，同意后不再每轮重复，内容一变重新确认；
///     无 QApplication 的环境（如测试/无头）不弹直接放行；可由配置关闭）
///
/// 配置通过 QSettings（分组 "scriptSecurity"）持久化；首次运行使用下方安全默认值。
class ScriptSecurityPolicy
{
public:
    static ScriptSecurityPolicy &instance();

    void load();
    bool save();
    /// OP-083：脚本安全策略是全局配置（持久化到 QSettings），写闸开启或已登录非 Engineer
    /// 时拒绝修改。返回空串表示允许。
    static QString configWriteRefusalReason();

    bool isEnabled() const { return m_enabled; }
    void setEnabled(bool v) { m_enabled = v; }

    QStringList allowedLanguages() const { return m_allowedLanguages; }
    void setAllowedLanguages(const QStringList &v) { m_allowedLanguages = v; }

    /// 执行前确认开关（2026-10-25 复核对：GUI 运行期可翻转，worker 每轮读 ⇒ 用原子）
    bool requireConfirmation() const { return m_requireConfirmation.load(std::memory_order_relaxed); }
    void setRequireConfirmation(bool v) { m_requireConfirmation.store(v, std::memory_order_relaxed); }

    /// 174 行拍板：会话级一次同意缓存。默认翻转成「开」之后，确认弹窗若逐轮重复会把
    /// 连续/硬触发产线卡死——所以同意按 (语言, 内容哈希) 记账：首次必问、同意一次本会话
    /// 内不再问、内容一变重新问。两枚为纯内存判定（无弹窗、无 QApplication 依赖），腿直接钉。
    bool scriptApproved(const QString &language, const QString &script) const;
    void approveScript(const QString &language, const QString &script) const;

    int maxExecutionMs() const { return m_maxExecutionMs; }
    /// 超时必须有限且为正：0/负值会让两条执行路径语义相反（沙箱不限时 / QProcess 秒杀）
    void setMaxExecutionMs(int v) { m_maxExecutionMs = qBound(1000, v, 3600000); }

    bool isolatedPython() const { return m_isolatedPython; }
    void setIsolatedPython(bool v) { m_isolatedPython = v; }

    bool stripEnvironment() const { return m_stripEnvironment; }
    void setStripEnvironment(bool v) { m_stripEnvironment = v; }

    bool auditLogEnabled() const { return m_auditLogEnabled; }
    void setAuditLogEnabled(bool v) { m_auditLogEnabled = v; }

    QString auditLogPath() const { return m_auditLogPath; }
    void setAuditLogPath(const QString &v) { m_auditLogPath = v; }

    bool blockWhenElevated() const { return m_blockWhenElevated; }
    void setBlockWhenElevated(bool v) { m_blockWhenElevated = v; }

    bool isSandboxEnabled() const { return m_sandboxEnabled; }
    void setSandboxEnabled(bool v) { m_sandboxEnabled = v; }

    /// 沙箱强度：
    ///   - PrivilegeStripped（默认）：去特权 + Low IL + Job Object + 句柄收敛。兼容性最好。
    ///   - AppContainer：在上一项基础上改用「普通用户令牌 + AppContainer 容器 SID」启动，
    ///     得到真正独立的文件/注册表视图（只能访问显式授权的路径 + 自己的容器目录），
    ///     且**不给任何能力 → 无网络**。
    /// 实测数据（restricted_token_probe.exe -ac）：容器内进程可正常启动；写用户临时目录被拒；
    /// 写容器专属目录成功；给解释器目录授权 (RX) 后 Python 可正常运行。
    /// 代价：解释器目录需要一次性 ACL 授权（grantInterpreterAccess）；配置文件首次创建
    /// 需要管理员权限；拿不到容器 SID 时**拒绝执行**（fail-closed，不会静默降级）。
    enum class SandboxMode { PrivilegeStripped, AppContainer };

    ScriptSecurityPolicy::SandboxMode sandboxMode() const { return m_sandboxMode; }
    void setSandboxMode(SandboxMode mode) { m_sandboxMode = mode; }

    /// 建立或派生 AppContainer 配置文件（幂等）。首次创建需要管理员权限。
    /// 返回 false 时 error 说明原因（此调用本身不抛错、不降级）。
    static bool ensureAppContainerProfile(QString *error = nullptr);
    /// 当前用户的 AppContainer 配置文件 SID 字符串；未建立时返回空。
    static QString appContainerSid();
    /// 为容器 SID 授予「读取 + 执行」权限，使解释器能在容器内启动。
    /// program 可以是解释器路径或 PATH 中的命令名（取其所在目录，含子目录）。
    /// 需要管理员权限；ACL 是持久的，通常只需执行一次。失败时 error 说明原因。
    static bool grantInterpreterAccess(const QString &program, QString *error = nullptr);

    /// 评估脚本是否允许执行。拒绝时通过 reason 返回原因。
    bool evaluate(const QString &language, const QString &script, QString &reason) const;

    /// 交互确认。requireConfirmation 为 false 时直接返回 true（即放行）。
    /// reason 非空时回传被拒原因（用户取消 / GUI 未接管 / 决策超时），避免审计误标
    bool requestConfirmation(const QString &language, const QString &script,
                             QString *reason = nullptr) const;

    /// 记录一次执行尝试到审计日志。
    void audit(const QString &language, const QString &script, bool allowed, const QString &reason) const;

    /// 构造受限的进程环境变量（剥离可注入变量，保留 PATH 以便定位解释器）。
    QProcessEnvironment buildEnvironment() const;

    /// 解释器隔离参数，例如 Python 返回 {"-I", "-E"}。
    QStringList interpreterFlags(const QString &language) const;

    /// 解释器可执行文件路径（按语言）——**始终返回可解析的绝对路径**：
    ///   - 配置了绝对路径 → 原样返回；
    ///   - 否则按 PATH 解析（findExecutable，不搜当前目录）；再退 exe 同目录（便携部署）；
    ///   - 全部失败 → 返回**空串**，调用方必须 fail-closed 拒绝执行并提示配置全路径。
    /// 意义：绝不把裸名交给启动接口——Windows 的 CreateProcess 搜索序会先看应用目录与
    /// 当前目录，攻击者放一个同名 python.exe 即可顶替"确认过的可信脚本"实际执行的解释器。
    /// 【重要】所有启动路径与容器授权必须取本函数返回值（同一来源）：
    /// 容器模式授权的是"哪个解释器"，启动的就必须是同一个，否则会以 0xC0000135 启动失败。
    QString interpreterPath(const QString &language) const;
    void setInterpreterPath(const QString &language, const QString &path);

    /// 当前进程是否以管理员（提权）身份运行。
    bool isElevated() const;

    /// 进程隔离（仅 Windows 生效，其它平台为空操作）：
    ///   - applyProcessSandbox：start() 之前调用（仅 QProcess 路径）。只设置
    ///     CREATE_BREAKAWAY_FROM_JOB，使子进程可脱离父作业并被纳入 Job Object 生命周期管理。
    ///     【重要】Qt 6.11 起 QProcess::CreateProcessArguments 不再提供 token 成员，
    ///     QProcess 路径自身无法降权；需要降权请使用 runWithRestrictedToken()
    ///     （CreateProcessAsUserW + 受限令牌，当前提供「去特权」）。
    ///   - attachJob：start() 成功之后调用，把子进程关入 Job Object，限制其
    ///     创建桌面/改显示设置/退出 Windows/读写剪贴板/跨句柄；并设置
    ///     KILL_ON_JOB_CLOSE，作业句柄关闭时整棵进程树被强杀，超时可控。
    ///     返回 false 表示 Job 建立/加入失败；沙箱开启时调用方必须拒绝执行脚本。
    ///   - closeJob：执行结束（含超时 kill 之后）调用，关闭作业句柄释放并触发杀树。
    /// 边界：Job Object 不限制网络访问；无受限令牌时脚本以当前用户完整权限运行，
    /// 仅适用于「内部可信脚本」场景，不构成不可信代码的安全隔离。
    void applyProcessSandbox(QProcess *proc);
    bool attachJob(QProcess *proc);
    void closeJob(QProcess *proc);

    /// 以「受限令牌」启动子进程并收集 stdout/stderr（仅 Windows 实现；其它平台返回 false）。
    ///
    /// 这是 Qt 6.11 移除 QProcess token 钩子后恢复降权的替代路径：用本次进程的受限令牌副本
    /// 启动解释器。**当前实际边界（勿夸大）**：
    ///   - 已施加：去除全部特权（仅剩 SeChangeNotifyPrivilege）；
    ///   - 已施加：低完整性级别（Low IL）——脚本无法写入 Medium 完整性的用户目录
    ///     （即无法改动用户文件/持久化），读取不受影响；
    ///   - 已施加：每次执行独立的 Low 私有临时目录，并把子进程 TEMP/TMP 指过去
    ///     （否则依赖 tempfile 的脚本会失败），执行结束即删除；
    ///   - 已施加：子进程脱离父作业并关入独立 Job Object，限制 UI/剪贴板/内存，
    ///     且 Job Object 的创建/配置/加入任一失败即终止子进程并拒绝执行（fail-closed）；
    ///   - 已施加：仅 stdout/stderr 两个管道写端被继承（PROC_THREAD_ATTRIBUTE_HANDLE_LIST），
    ///     父进程其它可继承句柄不会泄漏给脚本进程；
    ///   - 未施加：管理员组 deny-only、受限 SID 列表——实测二者均使**任何**子进程以
    ///     0xC0000142 退出，并已用「调试器 + 加载器快照」定位到确切失败点：Windows 自身的
    ///     KERNELBASE.dll 在 DLL_PROCESS_ATTACH 阶段失败（restricted_token_probe.exe -dbg 可复现）；
    ///   - 未施加：专用窗口站/桌面、网络隔离。
    /// 因此只能描述为「已去特权 + 低完整性 + 进程树/句柄约束」，不等于完整沙箱。
    /// - timeoutMs <= 0 表示不限时；cancelRequested() 返回 true 时立即终止子进程。
    /// - 返回 false 时 error 说明原因（令牌不可用/进程创建失败/进程隔离失败/超时/被取消）。
    bool runWithRestrictedToken(const QString &program,
                               const QStringList &args,
                               int timeoutMs,
                               const std::function<bool()> &cancelRequested,
                               QString &stdOut,
                               QString &stdErr,
                               QString &error,
                               int *exitCode = nullptr);

    /// 受限令牌是否已就绪（仅 Windows）；供自检/诊断使用
    bool hasRestrictedToken() const;

    /// 受限令牌自检摘要（用于上线验收/现场排查），形如：
    ///   privileges=1 adminSid=enabled integrity=Medium
    /// 字段含义：剩余特权数（去特权后应为 1，仅 SeChangeNotifyPrivilege）/
    /// 管理员组状态 / 完整性级别。
    /// 说明：adminSid 与 integrity 反映"实际生效"的降权程度，不夸大。
    QString restrictedTokenSelfCheck();

private:
    ScriptSecurityPolicy();
    /// 创建受限令牌（去特权）。注意：管理员组 deny-only 与低完整性级别
    /// 经实测会导致子进程 0xC0000142 STATUS_DLL_INIT_FAILED（专用窗口站/桌面
    /// 与降标签均未解决），故当前未施加，详见 .cpp 内注释。
    void ensureRestrictedToken();

    bool m_enabled = true;
    QStringList m_allowedLanguages = { QStringLiteral("Python"), QStringLiteral("Lua") };
    /// 174 行拍板：确认默认开启（原 false 属 146 行登记的取舍，本次按同粒度翻面配腿）。
    /// 2026-10-25 复核对：GUI 运行期可翻转（系统菜单开关），worker 每轮读 ⇒ 原子。
    std::atomic<bool> m_requireConfirmation{true};
    /// 同意缓存（thread-safe：ScriptNode::run 在执行线程进，弹窗经 BlockingQueuedConnection
    /// 切主线程——缓存读写两侧都可能从执行线程来，必须带锁；mutable 是判定方法的 const 面）。
    mutable QMutex m_approvalMutex;
    mutable QSet<QString> m_approvedScripts;
    int m_maxExecutionMs = 30000;
    bool m_isolatedPython = true;
    bool m_stripEnvironment = true;
    bool m_auditLogEnabled = true;
    QString m_auditLogPath;
    bool m_blockWhenElevated = true;
#if defined(Q_OS_WIN)
    bool m_sandboxEnabled = true;
#else
    /// 受限令牌与 Job Object 仅有 Windows 实现：非 Windows 平台若默认开启，
    /// 脚本会走「沙箱不可用」的 fail-closed 分支而完全无法执行，故此处默认关闭。
    bool m_sandboxEnabled = false;
#endif
    SandboxMode m_sandboxMode = SandboxMode::PrivilegeStripped;   // 沙箱强度（见上方 SandboxMode）
    QString m_pythonPath;   // 解释器路径（空 = 用 PATH 中的 python，见 interpreterPath）
    QString m_luaPath;      // 解释器路径（空 = 用 PATH 中的 lua）
    void *m_restrictedToken = nullptr;        // Windows HANDLE；非 Windows 恒为 nullptr
    mutable QMutex m_tokenMutex;              // 保护 m_restrictedToken 的创建与读取（多流程并发执行脚本）
};
