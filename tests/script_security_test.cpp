#include "ScriptSecurityPolicy.h"

#include <QtTest/QtTest>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QWidget>
#include <atomic>
#include "ScriptNode.h"
#include "SessionManager.h"
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

/// ScriptSecurityPolicy 行为验证
///
/// 验证四个关键控制点：
///  1. 语言白名单：仅放行 Python/Lua，未知语言一律拒绝
///  2. 解释器隔离：Python 默认返回 -I -E（忽略环境/用户 site）
///  3. 环境清理：剥离 PYTHONPATH/LD_PRELOAD 等可注入变量，保留 PATH
///  4. 审计日志：允许/拒绝动作写入结构化日志行
///  5. 总开关：disabled 时拦截一切执行
///  6. 解释器路径：未配置时解析为绝对路径（解析不到返回空串 fail-closed），绝不回落裸名
///
/// 注意：本测试只验证"策略决策逻辑"，不启动真实解释器，也不依赖 Python/Lua。
class ScriptSecurityPolicyTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void languageWhitelist_blocksUnknown();
    void interpreterFlags_isolation();
    void buildEnvironment_stripsDangerousVars();
    void audit_writesStructuredLog();
    void auditLogRotatesAtSizeLimit();
    void auditLogRotationFailureKeepsOriginalAndAppends();
    void toggleOff_blocksEverything();
    void sandbox_disabled_isNoOp();
    void sandboxMode_persistsAcrossLoad();
    void interpreterPath_persistsAndFallsBack();
    // 174 行（146 行预留的同粒度拍板兑现）：确认默认翻转 + 会话级一次同意缓存。
    // 放在套件末尾：defaults 腿要 load() 重灌全局状态，重灌面只对来到它后面的腿负责。
    void requireConfirmation_defaultsOn();
    void blockWhenElevated_defaultsOn();
    void approvalProof_sessionOncePerContent();
    // 2026-11-12：GUI 线程阻塞时审批必须有界返回（旧版 BlockingQueuedConnection 会互等挂死）
    void approvalFailsClosedWhenGuiThreadBlocked();
    void maxExecutionMsClamped();           // 非法超时值不得让两条执行路径语义相反
    void policyPanelRefusedUnderWritesBlockedAndOperator();  // OP-083：全局安全策略面板过写闸/角色闸
    void configWriteRefusalAndSaveRequireEditRole();  // OP-083：策略保存 API 与菜单开关共用判据
    void sandboxTogglePersistsAcrossLoad();  // OP-083：进程隔离开关切换后落 QSettings 并可重载
};

void ScriptSecurityPolicyTest::initTestCase()
{
    // 给本测试进程一个**确定且独立**的 QSettings 作用域：
    //   - 作用域不确定时 save()/load() 往返会悄悄落空（取决于组织名/应用名是否已被设置），
    //     本机实测表现为"什么都没写"；
    //   - 独立的应用名确保测试不会写进正式应用（VisionFlowPlatform）的设置里。
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform"));
    QCoreApplication::setApplicationName(QStringLiteral("VisionFlowPlatform-Test"));
    // 本套件测 evaluate/白名单/沙箱等策略语义，需要脚本在测试进程里能通过策略判定；
    // 测试进程可能以管理员身份运行，显式关闭「提权拒绝执行」这一项（默认值由
    // blockWhenElevated_defaultsOn 单独钉住）。
    ScriptSecurityPolicy::instance().setBlockWhenElevated(false);
}

void ScriptSecurityPolicyTest::languageWhitelist_blocksUnknown()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    QString reason;

    QVERIFY(p.evaluate(QStringLiteral("Python"), QStringLiteral("print(1)"), reason));
    QVERIFY(p.evaluate(QStringLiteral("Lua"), QStringLiteral("print(1)"), reason));

    // 不在白名单的语言必须被拒绝（防止通过 QProcess 启动 bash/cmd/powershell 等）
    QVERIFY(!p.evaluate(QStringLiteral("Bash"), QStringLiteral("echo hi"), reason));
    QVERIFY(!p.evaluate(QStringLiteral("cmd"), QStringLiteral("dir"), reason));
    QVERIFY(!reason.isEmpty());
}

void ScriptSecurityPolicyTest::interpreterFlags_isolation()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    p.setIsolatedPython(true);

    // Python 隔离模式：忽略环境、用户 site、PYTHON* 变量
    QStringList flags = p.interpreterFlags(QStringLiteral("Python"));
    QVERIFY(flags.contains(QStringLiteral("-I")));
    QVERIFY(flags.contains(QStringLiteral("-E")));

    // Lua 当前无等价的解释器级隔离参数
    QVERIFY(p.interpreterFlags(QStringLiteral("Lua")).isEmpty());
}

void ScriptSecurityPolicyTest::buildEnvironment_stripsDangerousVars()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    p.setStripEnvironment(true);

    // 先把变量真实写进父进程环境：否则"子环境里没有它"可能只是因为父进程也没有（空断言）。
    const QStringList injected = {
        QStringLiteral("PYTHONPATH"),
        QStringLiteral("PYTHONHOME"),
        QStringLiteral("LD_PRELOAD"),
        QStringLiteral("DYLD_INSERT_LIBRARIES"),
        QStringLiteral("LUA_INIT"),
        QStringLiteral("LUA_INIT_5_1"),
        QStringLiteral("LUA_INIT_5_2"),
        QStringLiteral("LUA_INIT_5_3"),
        QStringLiteral("LUA_INIT_5_4"),
        QStringLiteral("LUA_PATH"),
        QStringLiteral("LUA_PATH_5_1"),
        QStringLiteral("LUA_PATH_5_3"),
        QStringLiteral("LUA_PATH_5_4"),
        // 一个当前任何发行版都不会读的尾巴：用来锁"按 LUA_ 前缀整族剥"而不是按版本白名单剥
        // （写成具体版本清单的教训见 S-4：原表只有 *_5_4，另外三个版本一直是注入口）
        QStringLiteral("LUA_PATH_5_5"),
        QStringLiteral("LUA_CPATH"),
        QStringLiteral("LUA_CPATH_5_2"),
        QStringLiteral("LUA_CPATH_5_4")
    };
    QStringList restored;
    for (const QString &key : injected) {
        restored << QString::fromLocal8Bit(qgetenv(key.toLatin1().constData()));
        qputenv(key.toLatin1().constData(), "injected-by-test");
    }

    QProcessEnvironment env = p.buildEnvironment();

    // 可注入解释器行为的变量必须被剥离（含 Lua：LUA_INIT* 在脚本执行前就当代码跑）
    // 断言信息用 ASCII：QtTest 的 txt logger 在 Windows 上按本地代码页落盘，中文会变 GBK 字节
    for (const QString &key : injected) {
        QVERIFY2(!env.contains(key),
                 qPrintable(QStringLiteral("%1 leaked into child env").arg(key)));
    }

    // 反向对照：关闭剥离时同一个变量必须透传，证明上面的断言不是空断言
    p.setStripEnvironment(false);
    QProcessEnvironment unstripped = p.buildEnvironment();
    QVERIFY(unstripped.contains(QStringLiteral("LUA_INIT")));
    QVERIFY(unstripped.contains(QStringLiteral("LUA_PATH_5_3")));
    QVERIFY(unstripped.contains(QStringLiteral("PYTHONPATH")));
    p.setStripEnvironment(true);

    for (int i = 0; i < injected.size(); ++i) {
        const QByteArray value = restored.at(i).toLatin1();
        if (value.isEmpty()) {
            qunsetenv(injected.at(i).toLatin1().constData());
        } else {
            qputenv(injected.at(i).toLatin1().constData(), value);
        }
    }

    // PATH 必须保留，否则无法定位 python/lua 解释器本体
    QVERIFY(env.contains(QStringLiteral("PATH")));
}

void ScriptSecurityPolicyTest::audit_writesStructuredLog()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString logPath = dir.path() + QStringLiteral("/script-audit.log");
    p.setAuditLogPath(logPath);
    p.setAuditLogEnabled(true);

    p.audit(QStringLiteral("Python"), QStringLiteral("print('x')"), true, QString());
    p.audit(QStringLiteral("Bash"), QStringLiteral("rm -rf /"), false,
            QStringLiteral("语言 'Bash' 不在允许列表内，禁止执行"));

    QFile f(logPath);
    QVERIFY(f.exists());
    QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
    QByteArray content = f.readAll();
    QVERIFY(!content.isEmpty());
    // 每行应是合法 JSON，且包含语言与允许标志，便于事后溯源
    QVERIFY(content.contains("\"language\":\"Python\""));
    QVERIFY(content.contains("\"allowed\":true"));
    QVERIFY(content.contains("\"language\":\"Bash\""));
    QVERIFY(content.contains("\"allowed\":false"));
}

void ScriptSecurityPolicyTest::auditLogRotatesAtSizeLimit()
{
    // OP-072：审计日志必须有单文件上限；超限后轮转一代 .1，再继续追加新记录。
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.path() + QStringLiteral("/script-audit.log");
    const QString backupPath = logPath + QStringLiteral(".1");
    const QString prevPath = p.auditLogPath();
    const bool prevEnabled = p.auditLogEnabled();
    p.setAuditLogPath(logPath);
    p.setAuditLogEnabled(true);

    constexpr qint64 kLimit = 4 * 1024 * 1024;
    {
        QFile seed(logPath);
        QVERIFY(seed.open(QIODevice::WriteOnly));
        QVERIFY(seed.resize(kLimit));   // 已达上限的旧日志
        seed.close();
    }
    {
        QFile oldBackup(backupPath);
        QVERIFY(oldBackup.open(QIODevice::WriteOnly));
        oldBackup.write("stale-backup");
        oldBackup.close();
    }
    p.audit(QStringLiteral("Python"), QStringLiteral("print('rotate')"), true, QString());
    QVERIFY2(QFile::exists(backupPath), "超限审计日志未轮转到 .1");
    QCOMPARE(QFileInfo(backupPath).size(), kLimit);   // 旧备份被覆盖，当前日志成为新备份

    QFile current(logPath);
    QVERIFY(current.exists());
    QVERIFY(current.open(QIODevice::ReadOnly | QIODevice::Text));
    const QByteArray content = current.readAll();
    current.close();
    QCOMPARE(content.count('\n'), 1);   // 新文件只包含本次新增的一行
    QVERIFY(content.contains("\"language\":\"Python\""));
    QVERIFY(content.contains("\"allowed\":true"));
    QVERIFY(content.size() < kLimit);

    // 未达上限：继续追加，不再轮转，也不覆盖已有备份。
    p.audit(QStringLiteral("Lua"), QStringLiteral("print(1)"), true, QString());
    QVERIFY(QFileInfo(logPath).size() > content.size());
    QCOMPARE(QFileInfo(backupPath).size(), kLimit);

    p.setAuditLogPath(prevPath);
    p.setAuditLogEnabled(prevEnabled);
}

void ScriptSecurityPolicyTest::auditLogRotationFailureKeepsOriginalAndAppends()
{
    // OP-072：轮转失败（旧 .1 备份被占用）时不得删除/截断当前审计日志，
    // 必须保留原文件并继续追加，避免为控大小反而丢掉审计记录。
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logPath = dir.path() + QStringLiteral("/script-audit.log");
    const QString backupPath = logPath + QStringLiteral(".1");
    const QString prevPath = p.auditLogPath();
    const bool prevEnabled = p.auditLogEnabled();
    p.setAuditLogPath(logPath);
    p.setAuditLogEnabled(true);

    constexpr qint64 kLimit = 4 * 1024 * 1024;
    {
        QFile seed(logPath);
        QVERIFY(seed.open(QIODevice::WriteOnly));
        QVERIFY(seed.resize(kLimit));
        seed.close();
    }
#ifdef Q_OS_WIN
    {
        QFile oldBackup(backupPath);
        QVERIFY(oldBackup.open(QIODevice::WriteOnly));
        oldBackup.write("locked-backup");
        oldBackup.close();
    }
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(backupPath).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁住 .1 备份以注入轮转失败");
#endif
    p.audit(QStringLiteral("Python"), QStringLiteral("print('still-audited')"), true, QString());
#ifdef Q_OS_WIN
    CloseHandle(lock);
    QCOMPARE(QFileInfo(backupPath).size(), qint64(13));   // 旧备份原样保留（locked-backup）
    QVERIFY2(QFileInfo(logPath).size() > kLimit, "轮转失败时当前审计日志被截断/重建");
    QFile cur(logPath);
    QVERIFY(cur.open(QIODevice::ReadOnly | QIODevice::Text));
    const QByteArray tail = cur.readAll().right(256);
    QVERIFY2(tail.contains("\"language\":\"Python\""), "轮转失败时本次审计记录未追加");
#else
    Q_UNUSED(backupPath);
#endif
    p.setAuditLogPath(prevPath);
    p.setAuditLogEnabled(prevEnabled);
}

void ScriptSecurityPolicyTest::toggleOff_blocksEverything()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const bool prev = p.isEnabled();

    p.setEnabled(false);
    QString reason;
    QVERIFY(!p.evaluate(QStringLiteral("Python"), QStringLiteral("x"), reason));
    QVERIFY(!reason.isEmpty());

    p.setEnabled(prev);
    QVERIFY(p.evaluate(QStringLiteral("Python"), QStringLiteral("x"), reason));
}

void ScriptSecurityPolicyTest::sandbox_disabled_isNoOp()
{
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const bool prev = p.isSandboxEnabled();
    p.setSandboxEnabled(false);

    QProcess proc;
    // 未启用沙箱时：applyProcessSandbox 不应抛异常；attachJob 对未启动/未启用返回 false；
    // closeJob 对无作业句柄应安全无操作。该用例同时锁定沙箱 API 在所有平台可编译。
    p.applyProcessSandbox(&proc);
    QCOMPARE(p.attachJob(&proc), false);
    p.closeJob(&proc);

    p.setSandboxEnabled(prev);
}

void ScriptSecurityPolicyTest::sandboxMode_persistsAcrossLoad()
{
    // 沙箱强度必须跨进程记住（面板上切换后重启仍生效）。用真实的 save()/load() 往返验证。
    // 【重要】测试直接读写机器的 QSettings，结束后必须把设置恢复原状，
    // 否则会把状态留在本机、污染其它运行（沙箱模式一旦被留在 AppContainer，
    // 未做容器准备的机器上脚本会被整体拒绝执行）。
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const auto originalMode = p.sandboxMode();
    const QString originalAuditPath = p.auditLogPath();

    p.setSandboxMode(ScriptSecurityPolicy::SandboxMode::AppContainer);
    p.save();

    p.setSandboxMode(ScriptSecurityPolicy::SandboxMode::PrivilegeStripped);   // 模拟"换了个进程"
    p.load();
    QVERIFY(p.sandboxMode() == ScriptSecurityPolicy::SandboxMode::AppContainer);

    // 恢复现场（值 + 持久化）
    p.setSandboxMode(originalMode);
    p.setAuditLogPath(originalAuditPath);
    p.save();
    p.load();
    QVERIFY(p.sandboxMode() == originalMode);
}

void ScriptSecurityPolicyTest::interpreterPath_persistsAndFallsBack()
{
    // 解释器路径：现场常有多套 Python/venv，必须能显式指定并跨进程记住；
    // 未配置时**按 PATH 解析为绝对路径**（解析不到返回空串，由调用方 fail-closed）。
    // 安全不变量：绝不返回裸名/相对名——Windows 的 CreateProcess 搜索序会先看
    // 应用目录与当前目录，同名 exe 可顶替"确认过的可信脚本"实际执行的解释器。
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const QString original = p.interpreterPath(QStringLiteral("Python"));

    // ① 未配置 → 绝对路径或空串（本测试不依赖机器上装了 Python）
    p.setInterpreterPath(QStringLiteral("Python"), QString());
    const QString fallback = p.interpreterPath(QStringLiteral("Python"));
    QVERIFY2(fallback.isEmpty() || QFileInfo(fallback).isAbsolute(),
             qPrintable(QStringLiteral("未配置时不得返回裸名/相对名，实际: %1").arg(fallback)));

    // ② 显式路径 → save/load 往返保持（跨进程生效）
    p.setInterpreterPath(QStringLiteral("Python"), QStringLiteral("C:/Python314/python.exe"));
    p.save();
    p.setInterpreterPath(QStringLiteral("Python"), QString());
    p.load();
    QCOMPARE(p.interpreterPath(QStringLiteral("Python")), QStringLiteral("C:/Python314/python.exe"));

    // ③ 前后空格要清理（从资源管理器复制路径时常见）
    p.setInterpreterPath(QStringLiteral("Python"), QStringLiteral("  C:/x/python.exe  "));
    QCOMPARE(p.interpreterPath(QStringLiteral("Python")), QStringLiteral("C:/x/python.exe"));

    // 恢复现场（值 + 落盘）
    p.setInterpreterPath(QStringLiteral("Python"), original);
    p.save();
}

void ScriptSecurityPolicyTest::requireConfirmation_defaultsOn()
{
    // 174 行按拍板粒度配腿（146 行 EDGE 的「同粒度」要求）：默认值以成员初始化器为源，
    // 本腿先把本测试作用域的持久键卸掉再 load()——机上旧配置不进判定（QSettings 缓存
    // 经 load() 内 sync() 强制重读，与既有 save→load 往返同语义）。
    QSettings settings;
    settings.beginGroup(QStringLiteral("scriptSecurity"));
    settings.remove(QStringLiteral("requireConfirmation"));
    settings.endGroup();
    settings.sync();   // QSettings 析构才落盘：不 sync() 这一下 remove 赶在 load() 的读之前没有效
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    p.load();
    QVERIFY2(p.requireConfirmation(),
             "脚本执行确认须默认开启：出厂/未配置设备不得静默执行任意脚本");
}

void ScriptSecurityPolicyTest::blockWhenElevated_defaultsOn()
{
    // 提权进程默认拒绝执行脚本（安全默认）：卸掉持久键再 load()，确认默认值为 true。
    // 与 requireConfirmation_defaultsOn 同口径：默认值以成员初始化器为源，机上旧配置不进判定。
    QSettings settings;
    settings.beginGroup(QStringLiteral("scriptSecurity"));
    settings.remove(QStringLiteral("blockWhenElevated"));
    settings.endGroup();
    settings.sync();
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    p.load();
    QVERIFY2(p.blockWhenElevated(),
             "提权进程默认必须拒绝执行脚本（可在脚本节点面板显式关闭）");
    p.setBlockWhenElevated(true);
    p.save();
}

void ScriptSecurityPolicyTest::approvalProof_sessionOncePerContent()
{
    // 174 行两向腿：同意缓存按 (语言, 内容哈希) 记账——同内容首问必问、同意一次本会话
    // 不再问（否则连续模式逐轮弹窗卡死产线）；内容一变即换键，改过的脚本必须重新走确认。
    // 纯内存判定，不弹窗、无 QApplication 依赖。
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const bool savedConfirm = p.requireConfirmation();
    p.setRequireConfirmation(true);   // 缓存只在确认开启时被消费，腿与默认同态

    QVERIFY2(!p.scriptApproved(QStringLiteral("Python"), QStringLiteral("print(1)")),
             "未同意过的脚本不得自带「已确认」身份");
    p.approveScript(QStringLiteral("Python"), QStringLiteral("print(1)"));
    QVERIFY2(p.scriptApproved(QStringLiteral("Python"), QStringLiteral("print(1)")),
             "同意一次后本会话内不再重复确认");
    QVERIFY2(!p.scriptApproved(QStringLiteral("Python"), QStringLiteral("print(2)\r\nprint(3)")),
             "内容一变就换键：改过的脚本必须重新走一次确认");
    QVERIFY2(!p.scriptApproved(QStringLiteral("Lua"), QStringLiteral("print(1)")),
             "语言进了键：换语言不沿用同意");

    p.setRequireConfirmation(savedConfirm);
}

// 2026-11-12：由 QTEST_GUILESS_MAIN 改为 QTEST_MAIN。
// 原因：requestConfirmation 的跨线程审批路径只在存在 QApplication 时才走
// （guiless 下 qobject_cast<QApplication*> 为空，直接「无头放行」），
// 而「GUI 被阻塞时审批不能让整窗挂死」正是必须验证的行为。
// 其余 9 条腿都不依赖 GUI，改后照常通过；CMake 侧已显式链 Qt6::Widgets。
// 2026-11-12：旧实现用 Qt::BlockingQueuedConnection 无超时等 GUI 弹窗。GUI 线程若正阻塞在
// FlowExecutor::wait()（MainWindow 有 6 处，最长 15s；QThread::wait 不泵事件），投递过去的
// 弹窗根本不会执行，执行线程永远等不到返回——现场表现是「流程未能在 N 秒内停止」，
// 而用户看不到任何可操作的东西。
// 这条腿把 GUI 线程按住 1.5s（远超 500ms 接管超时），验证审批有界返回且 fail-closed。
void ScriptSecurityPolicyTest::approvalFailsClosedWhenGuiThreadBlocked()
{
    auto *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    QVERIFY2(app, "本套件未创建 QApplication，无法验证 GUI 线程审批路径");

    ScriptSecurityPolicy &policy = ScriptSecurityPolicy::instance();
    const bool saved = policy.requireConfirmation();
    policy.setRequireConfirmation(true);

    // 唯一内容：确保走「未缓存」路径，不被前面的会话级同意命中
    const QString script = QStringLiteral("print('approval-timeout-probe-%1')")
                               .arg(QDateTime::currentMSecsSinceEpoch());

    std::atomic_bool returned { false };
    std::atomic_bool accepted { true };
    QThread *worker = QThread::create([&policy, &returned, &accepted, script]() {
        accepted.store(policy.requestConfirmation(QStringLiteral("Python"), script));
        returned.store(true);
    });
    worker->start();

    // 阻塞 GUI 线程（本线程），模拟卡在 FlowExecutor::wait() 里
    QThread::msleep(1500);
    const bool didReturn = returned.load();
    const bool wasAccepted = accepted.load();
    // 先收线程再断言：避免断言失败提前 return 时留下未 join 的线程
    worker->wait(5000);
    delete worker;

    policy.setRequireConfirmation(saved);

    QVERIFY2(didReturn, "GUI 线程阻塞时审批必须超时返回，不能无限等（会挂死整窗）");
    QVERIFY2(!wasAccepted, "接管超时必须 fail-closed（拒绝脚本），不能放行");
}

void ScriptSecurityPolicyTest::maxExecutionMsClamped()
{
    ScriptSecurityPolicy &policy = ScriptSecurityPolicy::instance();
    const int original = policy.maxExecutionMs();
    policy.setMaxExecutionMs(0);
    QVERIFY2(policy.maxExecutionMs() >= 1000, "0 会被 QProcess 路径当成秒杀，必须钳到合法下限");
    policy.setMaxExecutionMs(-5);
    QVERIFY2(policy.maxExecutionMs() >= 1000, "负值必须钳到合法下限");
    policy.setMaxExecutionMs(5000000);
    QVERIFY2(policy.maxExecutionMs() <= 3600000, "超大值必须钳到合法上限");
    policy.setMaxExecutionMs(original);
}

void ScriptSecurityPolicyTest::policyPanelRefusedUnderWritesBlockedAndOperator()
{
    SessionManager *sm = SessionManager::instance();
    sm->logout();
    sm->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([sm]() {
        sm->logout();
        sm->setWritesBlocked(false);
    });
    ScriptSecurityPolicy &policy = ScriptSecurityPolicy::instance();
    const bool sandboxBefore = policy.isSandboxEnabled();
    const ScriptSecurityPolicy::SandboxMode modeBefore = policy.sandboxMode();
    const QString interpreterBefore = policy.interpreterPath(QStringLiteral("Python"));
    const int modeBeforeIndex = modeBefore == ScriptSecurityPolicy::SandboxMode::AppContainer ? 1 : 0;

    ScriptNode node;
    QScopedPointer<QWidget> panel(node.createParamPanel());
    QVERIFY2(!panel.isNull(), "脚本节点未创建参数面板");
    const auto findCheck = [](QWidget *root) -> QCheckBox * {
        for (QCheckBox *c : root->findChildren<QCheckBox *>()) {
            if (c->text().contains(QStringLiteral("进程隔离")))
                return c;
        }
        return nullptr;
    };
    const auto findPrepare = [](QWidget *root) -> QPushButton * {
        for (QPushButton *b : root->findChildren<QPushButton *>()) {
            if (b->text().contains(QStringLiteral("准备容器沙箱")))
                return b;
        }
        return nullptr;
    };
    QCheckBox *sandboxChk = findCheck(panel.data());
    auto *modeCombo = panel->findChild<QComboBox *>(QStringLiteral("scriptSandboxMode"));
    auto *interpEdit = panel->findChild<QLineEdit *>(QStringLiteral("scriptInterpreterPath"));
    QPushButton *prepareBtn = findPrepare(panel.data());
    QVERIFY2(sandboxChk && modeCombo && interpEdit && prepareBtn, "策略面板控件缺失");
    QVERIFY2(sandboxChk->isEnabled() && modeCombo->isEnabled() && interpEdit->isEnabled()
                 && prepareBtn->isEnabled(),
             "无会话且未开写闸时策略控件应可编辑");

    // 写闸开启：即使编程触发控件信号也必须回滚，策略值不得被改写
    sm->setWritesBlocked(true);
    sandboxChk->setChecked(!sandboxBefore);
    QCOMPARE(sandboxChk->isChecked(), sandboxBefore);
    QCOMPARE(policy.isSandboxEnabled(), sandboxBefore);
    modeCombo->setCurrentIndex(modeBeforeIndex == 1 ? 0 : 1);
    QCOMPARE(modeCombo->currentIndex(), modeBeforeIndex);
    QCOMPARE(policy.sandboxMode(), modeBefore);
    interpEdit->setText(QStringLiteral("C:/blocked/python.exe"));
    QMetaObject::invokeMethod(interpEdit, "editingFinished");
    QCOMPARE(interpEdit->text(), interpreterBefore);
    QCOMPARE(policy.interpreterPath(QStringLiteral("Python")), interpreterBefore);

    // 写闸下新建的同一面板控件直接禁用
    {
        QScopedPointer<QWidget> lockedPanel(node.createParamPanel());
        QVERIFY(lockedPanel);
        QCheckBox *lockedChk = findCheck(lockedPanel.data());
        auto *lockedCombo = lockedPanel->findChild<QComboBox *>(QStringLiteral("scriptSandboxMode"));
        auto *lockedEdit = lockedPanel->findChild<QLineEdit *>(QStringLiteral("scriptInterpreterPath"));
        QPushButton *lockedPrepare = findPrepare(lockedPanel.data());
        QVERIFY(lockedChk && lockedCombo && lockedEdit && lockedPrepare);
        QVERIFY2(!lockedChk->isEnabled() && !lockedCombo->isEnabled() && !lockedEdit->isEnabled()
                     && !lockedPrepare->isEnabled(),
                 "写闸下策略控件未禁用");
    }

    // Operator 登录：会话级权限同样拒绝改写全局安全策略
    sm->setWritesBlocked(false);
    sm->login(QStringLiteral("op"), QStringLiteral("Operator"));
    sandboxChk->setChecked(!sandboxBefore);
    QCOMPARE(sandboxChk->isChecked(), sandboxBefore);
    QCOMPARE(policy.isSandboxEnabled(), sandboxBefore);
    modeCombo->setCurrentIndex(modeBeforeIndex == 1 ? 0 : 1);
    QCOMPARE(modeCombo->currentIndex(), modeBeforeIndex);
    QCOMPARE(policy.sandboxMode(), modeBefore);
    interpEdit->setText(QStringLiteral("C:/operator/python.exe"));
    QMetaObject::invokeMethod(interpEdit, "editingFinished");
    QCOMPARE(interpEdit->text(), interpreterBefore);
    QCOMPARE(policy.interpreterPath(QStringLiteral("Python")), interpreterBefore);

    {
        QScopedPointer<QWidget> operatorPanel(node.createParamPanel());
        QVERIFY(operatorPanel);
        QCheckBox *operatorChk = findCheck(operatorPanel.data());
        QVERIFY(operatorChk);
        QVERIFY2(!operatorChk->isEnabled(), "Operator 登录下策略控件未禁用");
    }
}

void ScriptSecurityPolicyTest::configWriteRefusalAndSaveRequireEditRole()
{
    SessionManager *sm = SessionManager::instance();
    sm->logout();
    sm->setWritesBlocked(false);
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const bool confirmBefore = p.requireConfirmation();
    const int timeoutBefore = p.maxExecutionMs();
    const auto cleanup = qScopeGuard([&]() {
        sm->logout();
        sm->setWritesBlocked(false);
        p.setRequireConfirmation(confirmBefore);
        p.setMaxExecutionMs(timeoutBefore);
        p.save();
    });
    const auto persistedTimeout = []() {
        QSettings s;
        s.beginGroup(QStringLiteral("scriptSecurity"));
        const int v = s.value(QStringLiteral("maxExecutionMs"), -1).toInt();
        s.endGroup();
        return v;
    };
    const auto persistedConfirm = []() {
        QSettings s;
        s.beginGroup(QStringLiteral("scriptSecurity"));
        const bool v = s.value(QStringLiteral("requireConfirmation"), false).toBool();
        s.endGroup();
        return v;
    };

    QVERIFY(ScriptSecurityPolicy::configWriteRefusalReason().isEmpty());
    sm->login(QStringLiteral("eng-script-policy"), QStringLiteral("Engineer"));
    QVERIFY(ScriptSecurityPolicy::configWriteRefusalReason().isEmpty());
    QVERIFY(p.save());
    QCOMPARE(persistedTimeout(), timeoutBefore);
    QCOMPARE(persistedConfirm(), confirmBefore);

    sm->setWritesBlocked(true);
    const QString gateReason = ScriptSecurityPolicy::configWriteRefusalReason();
    QVERIFY2(gateReason.contains(QStringLiteral("出厂默认口令")), qPrintable(gateReason));
    const int deniedTimeout = timeoutBefore == 12345 ? 12346 : 12345;
    p.setMaxExecutionMs(deniedTimeout);
    QVERIFY2(!p.save(), "写闸下策略保存必须拒绝");
    QCOMPARE(persistedTimeout(), timeoutBefore);
    p.setMaxExecutionMs(timeoutBefore);

    sm->setWritesBlocked(false);
    sm->login(QStringLiteral("op-script-policy"), QStringLiteral("Operator"));
    const QString roleReason = ScriptSecurityPolicy::configWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色")), qPrintable(roleReason));
    p.setRequireConfirmation(!confirmBefore);
    QVERIFY2(!p.save(), "Operator 下策略保存必须拒绝");
    QCOMPARE(persistedConfirm(), confirmBefore);
    p.setRequireConfirmation(confirmBefore);

    sm->login(QStringLiteral("eng-script-policy-2"), QStringLiteral("Engineer"));
    QVERIFY(ScriptSecurityPolicy::configWriteRefusalReason().isEmpty());
    const int target = timeoutBefore == 4321 ? 4322 : 4321;
    p.setMaxExecutionMs(target);
    QVERIFY2(p.save(), "Engineer 下策略保存应放行");
    QCOMPARE(persistedTimeout(), target);
    p.setMaxExecutionMs(timeoutBefore);
    QVERIFY(p.save());
}

void ScriptSecurityPolicyTest::sandboxTogglePersistsAcrossLoad()
{
    SessionManager *sm = SessionManager::instance();
    sm->logout();
    sm->setWritesBlocked(false);
    ScriptSecurityPolicy &p = ScriptSecurityPolicy::instance();
    const bool original = p.isSandboxEnabled();
    const auto cleanup = qScopeGuard([&]() {
        sm->logout();
        sm->setWritesBlocked(false);
        p.setSandboxEnabled(original);
        p.save();
    });

    ScriptNode node;
    QScopedPointer<QWidget> panel(node.createParamPanel());
    QVERIFY2(!panel.isNull(), "脚本节点未创建参数面板");
    QCheckBox *sandboxChk = nullptr;
    for (QCheckBox *c : panel->findChildren<QCheckBox *>()) {
        if (c->text().contains(QStringLiteral("进程隔离"))) {
            sandboxChk = c;
            break;
        }
    }
    QVERIFY2(sandboxChk, "未找到进程隔离开关");
    QVERIFY2(sandboxChk->isEnabled(), "无会话且未开写闸时进程隔离开关应可编辑");

    const bool target = !original;
    sandboxChk->setChecked(target);
    QCOMPARE(p.isSandboxEnabled(), target);
    QSettings settings;
    settings.beginGroup(QStringLiteral("scriptSecurity"));
    QCOMPARE(settings.value(QStringLiteral("sandboxEnabled"), original).toBool(), target);
    settings.endGroup();

    p.setSandboxEnabled(original);   // 模拟重启前的内存旧值
    p.load();
    QCOMPARE(p.isSandboxEnabled(), target);
}

QTEST_MAIN(ScriptSecurityPolicyTest)

#include "script_security_test.moc"
