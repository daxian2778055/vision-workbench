#include "MainWindow.h"
#include "ComputeBackend.h"
#include "AppDatabase.h"
#include "ImageSaveQueue.h"
#include "DbWriteQueue.h"
#include "DataObject.h"
#include "AppLog.h"
#include "NodeSelfTest.h"
#include "DeepOcrSelfTest.h"
#include "I18n.h"
#include "SingleInstanceLock.h"
#include "VisionWorkbenchStyle.h"
#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QMutex>
#include <QAbstractNativeEventFilter>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QCheckBox>
#include <QSettings>
#include "HalconEnvCheck.h"
#include "StartupSettings.h"
#include "DatabaseSettings.h"
#include <exception>
#include <csignal>
#include <cstring>
#include <string>
#include <atomic>
#include <chrono>
#include <thread>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <windows.h>
#include <dbghelp.h>


// ImageFrame 已由 ImageFrame.h 声明 Q_DECLARE_METATYPE；main 中注册供跨线程队列信号使用。

// ---------- 异常信息收集与崩溃日志 ----------
namespace {

QMutex g_crashMutex;
/// AH9i：信号处理器专用的**启动时预开**裸句柄。信号上下文禁止 Qt 文件/字符串/锁操作，
/// 只能在预开句柄上做定长 WriteFile。
HANDLE g_signalLogHandle = INVALID_HANDLE_VALUE;
/// AH9l：事件循环退出后置位；此后任何 qWarning 不再触碰可能已析构的静态 QFile/QMutex。
std::atomic<bool> g_logShutdown{false};

namespace {

/// 崩溃路径专用锁（r19 P2）：SIGSEGV 若落在"已持 g_crashMutex 的线程"上，
/// QMutexLocker 会自锁、崩溃日志永远写不出来。这里 tryLock：拿不到就跳过串行化尽力写。
struct TryLocker {
    QMutex &mutex;
    bool held;
    explicit TryLocker(QMutex &m) : mutex(m), held(m.tryLock(200)) {}
    ~TryLocker() { if (held) mutex.unlock(); }
};

}   // namespace


// ---- 数据库历史数据自动清理策略 ----
// WS-12：保留天数改由软件设置（DatabaseSettings，默认 30 天）决定，不再写死。
constexpr int kDatabasePurgeFirstDelayMs = 60 * 1000;          ///< 启动后首次清理的延迟
constexpr int kDatabasePurgeIntervalMs = 24 * 60 * 60 * 1000;  ///< 之后每日清理一次

namespace {
constexpr qint64 kCrashLogMaxBytes = 2 * 1024 * 1024;   ///< 崩溃日志单文件上限（超限轮转）

/// 超过上限轮转一代：crash.log → crash.log.1（旧的 .1 覆盖），防长跑崩溃循环写满磁盘
void rotateCrashLogIfNeeded(const QString &path)
{
    QFile f(path);
    if (!f.exists() || f.size() < kCrashLogMaxBytes) {
        return;
    }
    const QString backup = path + QStringLiteral(".1");
    QFile::remove(backup);
    QFile::rename(path, backup);
}

/// 确保日志目录存在、按需轮转，并返回崩溃日志路径。
/// 固定落在 **exe 旁 logs/**（与部署目录结构一致）：历史实现用 QDir::current()
/// （进程工作目录）——双击、命令行、快捷方式启动会落到不同目录，现场"找不到
/// 崩溃日志"多半是这个原因；且旧实现只 append、无上限。
/// 解析可执行文件所在目录：启动最早期的崩溃日志路径计算发生在 QApplication 构造之前，
/// 此时调用 QCoreApplication::applicationDirPath() 会让 Qt 打印
/// "Please instantiate the QApplication object first" 告警（且告警会再次进入日志处理器形成递归）。
/// 无 QCoreApplication 实例时回退到 Win32 模块路径，正常启动时行为与 Qt 一致。
QString executableDir()
{
    if (QCoreApplication::instance()) {
        return QCoreApplication::applicationDirPath();
    }
    wchar_t buffer[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return QDir::currentPath();
    }
    return QFileInfo(QString::fromWCharArray(buffer, static_cast<int>(len))).absolutePath();
}

QString prepareCrashLog()
{
    const QString dir = QDir(executableDir())
                            .absoluteFilePath(QStringLiteral("logs"));
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/crash.log");
    rotateCrashLogIfNeeded(path);
    return path;
}
}   // namespace

/// 将所有 Qt 警告/错误/致命日志同时写入崩溃日志文件
void crashLogHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    // 2026-10-30 r19 P1-3：每条日志都要 open/append/close（实测约 3,900 行/s 上限），
    // 而执行器每节点每轮写 2 条 debug，201 轮/秒时是数千行/秒——默认不再落文件。
    // 需要排查时设环境变量 VFP_LOG_DEBUG=1 再启动。
    if (type == QtDebugMsg && !qEnvironmentVariableIsSet("VFP_LOG_DEBUG"))
        return;
    Q_UNUSED(ctx)
    static const QString levelStr[] = {
        QStringLiteral("Debug"), QStringLiteral("Warning"),
        QStringLiteral("Critical"), QStringLiteral("Fatal"), QStringLiteral("Info")
    };
    int idx = qBound(0, static_cast<int>(type), 4);

    // AH9l：QApplication 已拆后静态日志资源进入析构，消息处理器必须早退。
    if (g_logShutdown.load(std::memory_order_acquire))
        return;
    TryLocker locker(g_crashMutex);
    // 拿不到锁就别写同一个 static QFile（r19 P2 复核）：没有互斥保护的文件句柄
    // 多线程同时写会交错甚至崩，宁可只留 stderr。
    if (!locker.held) {
        if (type != QtDebugMsg)
            fprintf(stderr, "%s\n", qPrintable(msg));
        return;
    }

    // 常开句柄（2026-10-30 r19 P1-3 余量）：原先每条都 open/append/close + 一次体积检查，
    // 高频时开销全在文件 IO。现在平时只 write；每 256 条才重开一次，轮转检查随之摊薄
    // （2,400 行/秒时：原先 2,400 次 open/close/秒 → 现在约 9 次/秒）。
    static QFile s_logFile;
    static int s_sinceReopen = 0;
    if (!s_logFile.isOpen() || ++s_sinceReopen >= 256) {
        if (s_logFile.isOpen())
            s_logFile.close();
        s_sinceReopen = 0;
        s_logFile.setFileName(prepareCrashLog());   // 体积检查 + 轮转在这里
        if (!s_logFile.open(QIODevice::Append | QIODevice::Text))
            return;
    }
    {
        QTextStream out(&s_logFile);
        out << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
            << " [" << levelStr[idx] << "] " << msg << '\n';
        out.flush();
    }

    // 保留默认输出
    if (type != QtDebugMsg)
        fprintf(stderr, "%s\n", qPrintable(msg));
}

/// 未捕获 C++ 异常记录
void uncaughtExceptionHandler()
{
    try {
        throw;
    } catch (const std::exception &e) {
        TryLocker locker(g_crashMutex);
        const QString logPath = prepareCrashLog();
        QFile file(logPath);
        if (file.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream out(&file);
            out << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
                << " [UncaughtException] " << e.what() << '\n';
            file.close();
        }
        fprintf(stderr, "Uncaught exception: %s\n", e.what());
    } catch (...) {
        fprintf(stderr, "Uncaught unknown exception\n");
    }
    std::terminate();
}

/// 崩溃调用栈（利用启动时初始化的符号表解析函数名）
void dumpStackToLog(QTextStream &out)
{
    constexpr int kMaxFrames = 32;
    void *frames[kMaxFrames] = { nullptr };
    const USHORT count = CaptureStackBackTrace(0, kMaxFrames, frames, nullptr);

    out << "  Stack trace (" << count << " frames):\n";
    // 跳过本函数与 signalHandler 自身
    const int skip = 2;
    for (int i = skip; i < count; ++i) {
        char symbolBuf[sizeof(SYMBOL_INFO) + 256] = { 0 };
        auto *sym = reinterpret_cast<SYMBOL_INFO *>(symbolBuf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 addr = reinterpret_cast<DWORD64>(frames[i]);
        if (SymFromAddr(GetCurrentProcess(), addr, nullptr, sym)) {
            out << QStringLiteral("    #%1  0x%2  %3\n")
                       .arg(i - skip, 2)
                       .arg(addr, 0, 16)
                       .arg(QString::fromLocal8Bit(sym->Name, static_cast<int>(sym->NameLen)));
        } else {
            out << QStringLiteral("    #%1  0x%2\n")
                       .arg(i - skip, 2)
                       .arg(addr, 0, 16);
        }
    }
}

void signalHandler(int sig)
{
    // AH9i：信号处理器只能做 async-signal-safe 的事。原实现在这里调 QMutex::tryLock、
    // QDir/QFile/QDateTime/QString::arg/SymFromAddr——若故障线程正持有 malloc/Qt 内部锁
    // （或同一个 g_crashMutex）就会自锁或二次崩溃，连日志都留不下。
    // 现在只往启动阶段预开的句柄写一条定长 ASCII 记录；完整栈与现场交给 SEH/minidump。
    if (g_signalLogHandle != INVALID_HANDLE_VALUE) {
        char buf[96];
        unsigned pos = 0;
        const char prefix[] = "\n[CrashSignal] sig=";
        for (unsigned i = 0; i < sizeof(prefix) - 1 && pos < sizeof(buf) - 8; ++i)
            buf[pos++] = prefix[i];
        char num[16];
        unsigned n = 0;
        unsigned int v = static_cast<unsigned int>(sig);
        if (v == 0)
            num[n++] = '0';
        while (v > 0 && n < sizeof(num)) {
            num[n++] = static_cast<char>('0' + (v % 10));
            v /= 10;
        }
        while (n > 0 && pos < sizeof(buf) - 1)
            buf[pos++] = num[--n];
        buf[pos++] = '\n';
        DWORD written = 0;
        WriteFile(g_signalLogHandle, buf, pos, &written, nullptr);
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

/// SEH 异常（访问违例等）处理：记录文本栈 + 生成 minidump（.dmp），供现场回溯
LONG WINAPI sehHandler(EXCEPTION_POINTERS *ep)
{
    // 崩溃产物固定落在 exe 旁 logs/（与部署结构一致，避免随进程工作目录漂移）
    const QString dir = QDir(QCoreApplication::applicationDirPath())
                            .absoluteFilePath(QStringLiteral("logs"));
    QDir().mkpath(dir);

    // 1) 文本栈
    {
        TryLocker locker(g_crashMutex);
        const QString logPath = dir + QStringLiteral("/crash.log");
        rotateCrashLogIfNeeded(logPath);
        QFile file(logPath);
        if (file.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream out(&file);
            out << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
                << " [SEH Exception] code=0x"
                << QString::number(static_cast<quint32>(ep ? ep->ExceptionRecord->ExceptionCode : 0), 16)
                << '\n';
            dumpStackToLog(out);
            file.close();
        }
    }

    // 2) minidump（供 WinDbg/VS 离线分析）
    {
        TryLocker locker(g_crashMutex);
        const QString dmpPath = dir + QStringLiteral("/crash.dmp");
        HANDLE hFile = CreateFileW(dmpPath.toStdWString().c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei;
            memset(&mei, 0, sizeof(mei));
            mei.ThreadId = GetCurrentThreadId();
            mei.ExceptionPointers = ep;
            mei.ClientPointers = FALSE;
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFile,
                              MiniDumpNormal, ep ? &mei : nullptr, nullptr, nullptr);
            CloseHandle(hFile);
        }
    }

    return EXCEPTION_EXECUTE_HANDLER;
}

/// 重复启动时把已运行实例"叫到前台"：第二实例广播注册消息，运行中的实例收到后把当前活动窗口
/// （可能是登录对话框等模态框，其次才是主窗口）抬到前台。它自身不持有单实例锁、随后即退出。
class ActivateRequestFilter : public QAbstractNativeEventFilter
{
public:
    explicit ActivateRequestFilter(MainWindow *window) : m_window(window) {}

    static void setActivateMessage(UINT id) { ms_activateMsg = id; }

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override
    {
        Q_UNUSED(eventType);
        Q_UNUSED(result);
        if (!ms_activateMsg)
            return false;
        auto *msg = static_cast<MSG *>(message);
        if (!msg || msg->message != ms_activateMsg)
            return false;

        QWidget *target = QApplication::activeWindow();   // 优先抬当前活动窗口（模态框也能被抬起来）
        if (!target)
            target = m_window;
        if (target) {
            if (target->isMinimized())
                target->showNormal();
            else
                target->show();
            target->raise();
            target->activateWindow();
            // Qt 的 activateWindow() 在 Windows 前台锁下不保证成功，补一次原生调用
            if (HWND hwnd = reinterpret_cast<HWND>(target->winId()))
                SetForegroundWindow(hwnd);
            qWarning("VisionFlowPlatform: activation request received, window brought to front.");
        }
        return false;
    }

private:
    MainWindow *m_window;
    static UINT ms_activateMsg;
};

UINT ActivateRequestFilter::ms_activateMsg = 0;

} // namespace

int main(int argc, char *argv[])
{
    // 计算后端（OpenCV T-API）必须在任何 cv:: 运算之前应用
    ComputeBackend::instance().init();
    // 单实例保护：多开会导致相机/串口/SQLite 资源冲突
    const QString lockPath =
        QDir::temp().filePath(QStringLiteral("VisionFlowPlatform.lock"));
    QLockFile instanceLock(lockPath);
    // 供 MainWindow 的语言切换重启路径在 startDetached 前显式释放（锁本体仍在此作用域）
    setSingleInstanceLock(&instanceLock);
    // 残留锁必须能自愈：此前 setStaleLockTime(0) = 永不视为过期，而锁文件放在 %TEMP% 不会随进程退出
    // 自动清除——任何一次崩溃/强杀/重启之后，之后每次启动都会走"已在运行"分支（且该分支自己会崩，
    // 见下），现场表现就是"软件再也打不开"。改用 QLockFile 默认的 30s：它只在"锁文件超时 **且**
    // 持有者进程已不存在"时才回收，故不会误抢正在运行实例的锁。
    // 已运行实例的"激活"通道：注册一条进程间消息，第二实例广播它，运行中的实例收到后把窗口提到前台。
    // 用注册消息（RegisterWindowMessage）而非窗口标题/类名匹配——标题随方案名变化，靠不住。
    const UINT activateMsg = RegisterWindowMessageW(L"VisionFlowPlatform.Activate");
    ActivateRequestFilter::setActivateMessage(activateMsg);

    // 自检模式（--selftest-nodes / --selftest-deepocr）是命令行工具：不建窗、不抢前台，
    // 而且**可能正要在软件运行时执行**。旧顺序把单实例锁放在自检分支之前，导致
    // 软件开着时跑自检直接 return 1 —— 与"自检失败"同码，部署脚本无法区分。
    // 这里用 argv 直接判断（QCoreApplication 尚未构造，不能用 arguments()）。
    bool selftestMode = false;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (a && (std::strcmp(a, "--selftest-nodes") == 0
                  || std::strcmp(a, "--selftest-deepocr") == 0)) {
            selftestMode = true;
            break;
        }
    }

    // WS-04：开机软件自启动（注册表 Run 项带 --autostart --delay=N）。
    // 延时在单实例锁之前等待：延时期间用户手动启动可立即进入；延时到点后发现已有实例则走"已在运行"分支退出。
    QStringList startupArgs;
    for (int i = 1; i < argc; ++i)
        startupArgs << QString::fromLocal8Bit(argv[i]);
    int autostartDelaySec = 0;
    const bool autostartLaunch = StartupSettings::parseAutostartArgs(startupArgs, &autostartDelaySec);
    if (autostartLaunch && !selftestMode && autostartDelaySec > 0) {
        std::this_thread::sleep_for(std::chrono::seconds(autostartDelaySec));
    }

    if (!selftestMode && !instanceLock.tryLock(100)) {
        // 已有一个实例在运行：把它的窗口提到前台，然后自己退出（不再弹需要点确认的框）。
        // ⚠ 该分支必须先于 QApplication（要在最早期挡住多开），因此**不能用 QMessageBox**：在
        // QApplication 之前构造任何 QWidget 都会触发 Qt fail-fast（0xC0000409 静默崩溃，
        // 用户看到的就是"双击打不开"）。
        AllowSetForegroundWindow(ASFW_ANY);   // 授权对端抢前台（否则对端受前台锁限制抬不起来）
        const BOOL posted = activateMsg ? PostMessageW(HWND_BROADCAST, activateMsg, 0, 0) : FALSE;
        qWarning("VisionFlowPlatform is already running; asked it to come to the foreground.");
        if (!posted) {
            // 广播失败（极少见）：退回原生提示，至少让用户知道原因（仍不依赖 Qt Widgets）
            MessageBoxW(nullptr, L"程序已在运行，请查看任务栏或其他窗口。", L"VisionFlowPlatform",
                        MB_OK | MB_ICONINFORMATION);
        }
        return 1;
    }

    try {
        qInstallMessageHandler(crashLogHandler);
        std::set_terminate(uncaughtExceptionHandler);
        {
            // AH9i：在用信号处理器之前开好裸句柄，路径计算/目录创建都在正常上下文中完成。
            const std::wstring logPath = prepareCrashLog().toStdWString();
            g_signalLogHandle = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        std::signal(SIGABRT, signalHandler);
        std::signal(SIGSEGV, signalHandler);
        std::signal(SIGILL, signalHandler);
        std::signal(SIGFPE, signalHandler);

        // 未处理 SEH 异常（访问违例等）统一走 minidump + 文本栈
        SetUnhandledExceptionFilter(sehHandler);

        // 初始化符号表，供崩溃调用栈解析函数名
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);

        QApplication a(argc, argv);

        // WS-04：--autostart 只在「开机软件自启动」仍开启时生效（防止残留注册表项在关闭后仍自启）
        if (autostartLaunch) {
            const StartupSettings::LoadResult startupCfg = StartupSettings::loadConfig();
            if (!startupCfg.config.autostartEnabled) {
                qWarning("VisionFlowPlatform: --autostart ignored: autostart is disabled in settings");
                return 0;
            }
            qWarning("VisionFlowPlatform: autostart launch (delay %d s)", autostartDelaySec);
        }

        // ADR-20261223：非 OCR 启动路径不设置/不加载任何 HALCON 组件；
        // 便携部署的 HALCONROOT 自举由 DeepOCR 插件按需加载时自行处理。

        // 主题/调色板必须在**任何 QWidget 构造之前**应用。原先放在 MainWindow 构造
        // 中途（此前已创建上百个控件），早建的控件拿不到新 palette，深浅混杂；
        // 与翻译安装一样属于启动早期设置，故上移到这里。
        VisionWorkbenchStyle::applyFusionDarkPalette(&a);

        // 国际化（G-P1-5）：在 MainWindow 构造前安装翻译，使 UI 在构建期即取翻译文本。
        I18n::installTranslators(a);

        // DeepOCR 现场自检：换机部署后一条命令验证「HALCON 运行时 + dl/ 预训练模型 +
        // 识别结果」，不建库、不起 UI。放在 --selftest-nodes 之前，避免无谓地建自检库。
        if (a.arguments().contains(QStringLiteral("--selftest-deepocr"))) {
            const QStringList args = a.arguments();
            const int idx = args.indexOf(QStringLiteral("--selftest-deepocr"));
            QTextStream out(stdout);
            // 支持 --key 与 --key=value 两种形式；非法值必须显式失败，不能静默改写口径
            const auto argAfter = [&args](const QString &key) -> QString {
                const int i = args.indexOf(key);
                if (i >= 0 && i + 1 < args.size() && !args.at(i + 1).startsWith(QLatin1Char('-')))
                    return args.at(i + 1);
                const QString prefix = key + QLatin1Char('=');
                for (const QString &a : args)
                    if (a.startsWith(prefix)) return a.mid(prefix.size());
                return QString();
            };
            const QString target =
                (idx + 1 < args.size() && !args.at(idx + 1).startsWith(QLatin1Char('-')))
                    ? args.at(idx + 1)
                    : QDir::currentPath();
            // 默认 recognition(2)：实测 auto/detection 只返回检测结果、不含 word 数组，
            // 当前解析逻辑下拿不到识别文本，自检要的是"能读到字"这条最关键的证据。
            const QString modeText = argAfter(QStringLiteral("--mode"));
            int mode = 2;
            if (!modeText.isEmpty()) {
                bool ok = false;
                mode = modeText.toInt(&ok);
                if (!ok || mode < 0 || mode > 2) {
                    out << "非法 --mode（须为 0=auto/1=detection/2=recognition）: " << modeText << Qt::endl;
                    return 2;
                }
            }
            const QString minConfText = argAfter(QStringLiteral("--min-conf"));
            double minConf = 0.3;
            if (!minConfText.isEmpty()) {
                bool ok = false;
                minConf = minConfText.toDouble(&ok);
                if (!ok || minConf < 0.0 || minConf > 1.0) {
                    out << "非法 --min-conf（须为 0..1）: " << minConfText << Qt::endl;
                    return 2;
                }
            }
            // --limit：批量样本很多时可先跑前 N 张冒个头（默认 200 防止误扫超大目录）
            const QString limitText = argAfter(QStringLiteral("--limit"));
            int limit = 200;
            if (!limitText.isEmpty()) {
                bool ok = false;
                limit = limitText.toInt(&ok);
                if (!ok || limit < 1) {
                    out << "非法 --limit（须为正整数）: " << limitText << Qt::endl;
                    return 2;
                }
            }
            const QStringList images = DeepOcrSelfTest::collectImages(target, limit);
            if (images.isEmpty()) {
                out << "未找到可测图片: " << target << Qt::endl;
                return 2;
            }
            out << "DeepOCR 自检: " << images.size() << " 张（目录含子目录递归，上限 "
                << limit << "），mode=" << mode
                << "（0=auto/1=detection/2=recognition），minConfidence=" << minConf
                << Qt::endl;
            QVector<DeepOcrSelfTest::ImageResult> results =
                DeepOcrSelfTest::runAll(images, mode, minConf);
            // 递归后不同子目录可能同名，CSV 用相对根目录的路径区分
            const QDir rootDir(QFileInfo(target).isDir() ? target
                                                         : QFileInfo(target).absolutePath());
            for (DeepOcrSelfTest::ImageResult &r : results)
                r.relativePath = rootDir.relativeFilePath(r.path);
            out << DeepOcrSelfTest::formatReport(results) << Qt::endl;
            bool csvOk = true;
            const QString csvPath = argAfter(QStringLiteral("--csv"));
            if (!csvPath.isEmpty()) {
                QFile csv(csvPath);
                if (csv.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    QTextStream ts(&csv);
                    ts.setEncoding(QStringConverter::Utf8);
                    ts << QChar(0xFEFF) << DeepOcrSelfTest::formatCsv(results) << Qt::endl;
                    // Z1：open() 成功不代表写成功——磁盘满/网络盘断开在 flush/close 才暴露。
                    // CLI 不能弹 ExportWriteCheck 的 MessageBox，但同样必须查 status + flush。
                    ts.flush();
                    const bool streamOk = ts.status() == QTextStream::Ok;
                    const bool flushOk = csv.flush();
                    csv.close();
                    csvOk = streamOk && flushOk;   // 声明了 --csv 却没完整产物：退出码不能报成功
                    if (csvOk)
                        out << "CSV 已写出: " << csvPath << Qt::endl;
                    else
                        out << "CSV 写出失败: " << csvPath << " " << csv.errorString() << Qt::endl;
                } else {
                    csvOk = false;
                    out << "CSV 写出失败: " << csvPath << Qt::endl;
                }
            }
            bool allOk = true;
            for (const DeepOcrSelfTest::ImageResult &r : results)
                allOk = allOk && r.ok;
            return (allOk && csvOk) ? 0 : 1;
        }

        // 节点自检模式：遍历全部注册节点实例化+init+空输入运行，输出报告后退出
        if (a.arguments().contains(QStringLiteral("--selftest-nodes"))) {
            // P1：自检会实例化并 run 全部算子，其中「数据记录」算子要写库。原先这个分支
            // 在下面的 initialize() 之前就 return，于是每次自检都有一条检测结果写在
            // **从未初始化**的连接上（现场日志里的 "Parameter count mismatch" 就是这条路径）。
            // 现在自检前先初始化，但用一条**自检专用库**：生产库 data/visionflow.db
            // 不能被自检记录污染——那会往良率与追溯里插假数据。
            const QString selftestDb = QDir(QCoreApplication::applicationDirPath())
                                           .filePath(QStringLiteral("selftest_nodes.db"));
            if (!AppDatabase::instance()->initialize(selftestDb)) {
                VFP_DEBUG << "Selftest database init failed:"
                          << AppDatabase::instance()->lastDatabaseError();
            }
            return runNodeSelfTest();
        }

        // Initialize application database
        // P1：返回值原先丢掉。数据库打不开或建表失败时界面照常可用，只是从此每一条
        // 检测记录都写不出去，而现场看不到任何提示（写侧的失败又被静默吞掉，见下）。
        // 这里**不据此终止启动**：检测本身还能跑，因记录功能故障而停机代价更大；
        // 改成留一行带诊断的启动日志，之后的每次写失败都会显式报出来
        // （数据记录算子判红 / 执行器轮末 executionError，见 RecordNode 与 FlowExecutor）。
        if (!AppDatabase::instance()->initialize()) {
            VFP_DEBUG << "AppDatabase initialize failed, 检测记录将无法落库:"
                      << AppDatabase::instance()->lastDatabaseError();
        }

        // 启动不做任何 HALCON 检测（ADR-20261223）：非 OCR 主链路零 HALCON 依赖；
        // DeepOCR 插件缺失/异常时由 DeepOCR 节点执行轮显式判红。

        // 历史数据清理（控制数据库增长）。
        // 注意：purgeOldRecords 内含 VACUUM（重写整个库文件），原先在启动路径上同步执行，
        // 直接挤占启动时间并与 NFR1.2（启动 ≤3 秒）冲突；而连续运行数周的设备也只在重启时才清理。
        // 改为：启动后延迟执行 → 之后每日一次 → 放到后台线程执行（不阻塞界面）。
        // 后台线程可安全访问数据库：AppDatabase 已按线程建立独立连接（见 threadDatabase）。
        auto *purgeTimer = new QTimer(&a);
        // AH9k：QFuture 必须留句柄，进程退出前排空。原实现丢弃 future，VACUUM 可能与
        // QApplication/数据库线程数据一起被拆，退出期 Qt 告警或崩溃。
        auto purgeFuture = std::make_shared<QFuture<void>>();
        auto runPurge = [purgeFuture]() {
            *purgeFuture = QtConcurrent::run([]() {
                // WS-12：保留天数来自软件设置（默认 30 天）；配置非法时显式留痕并按默认执行
                const DatabaseSettings::LoadResult retain = DatabaseSettings::loadRetainDays();
                if (!retain.error.isEmpty())
                    qWarning() << "DatabaseSettings:" << retain.error;
                bool complete = true;
                AppDatabase::instance()->purgeOldRecords(retain.retainDays, &complete);
                if (!complete) {
                    VFP_DEBUG << "AppDatabase purgeOldRecords incomplete:"
                              << AppDatabase::instance()->lastDatabaseError();
                }
            });
        };
        purgeTimer->setInterval(kDatabasePurgeIntervalMs);
        QObject::connect(purgeTimer, &QTimer::timeout, &a, runPurge);
        QObject::connect(&a, &QCoreApplication::aboutToQuit, &a, [purgeTimer, purgeFuture]() {
            purgeTimer->stop();
            if (purgeFuture->isRunning())
                purgeFuture->waitForFinished();
            // WS-19：退出前先写完后台存图与写库队列；超时剩余落 JSONL 兜底并记录。
            QStringList remainingPaths;
            const int pendingImages = ImageSaveQueue::instance()->drainForExit(5000, &remainingPaths);
            if (pendingImages > 0)
                qWarning() << "ImageSaveQueue flush timeout on quit:" << pendingImages << remainingPaths;
            const int pendingDb = DbWriteQueue::instance()->flush(5000);
            if (pendingDb > 0)
                qWarning() << "DbWriteQueue flush timeout on quit:" << pendingDb;
            const int spillFailed = DbWriteQueue::instance()->spillRemaining();
            if (spillFailed > 0)
                qWarning() << "DbWriteQueue spillRemaining failed:" << spillFailed;
        });
        QTimer::singleShot(kDatabasePurgeFirstDelayMs, &a, [purgeTimer, runPurge]() {
            runPurge();
            purgeTimer->start();   // 首次完成后开始每日周期
        });

        qRegisterMetaType<ImageFrame>("ImageFrame");
        qRegisterMetaType<MeasureResult>("MeasureResult");
        qRegisterMetaType<QVector<double>>("QVector<double>");

        // 界面预览模式（P1-6 菜单核对）：跳过登录、建立只读会话。
        // 仅在显式传 --preview-ui 时启用；正常启动的鉴权路径完全不变。
        const bool previewUi = a.arguments().contains(QStringLiteral("--preview-ui"));
        if (previewUi)
            qInfo("VisionFlowPlatform: preview UI mode (read-only, login skipped)");

        MainWindow w(nullptr, previewUi);
        // 取消登录（A1-②）：MainWindow 构造期弹的登录框被取消/关闭 ⇒ 不建立会话，
        // 也就不该有主界面。历史实现会给一个 guest/Operator 免鉴权会话然后照常显示窗口。
        if (!w.loginAccepted()) {
            return 0;
        }
        // 重复启动 → 把本实例窗口（或当前活动对话框）提到前台：由第二实例广播的注册消息驱动
        ActivateRequestFilter activateFilter(&w);
        a.installNativeEventFilter(&activateFilter);
        w.show();
        // P2-1：欢迎页在主界面首帧之后弹出（配置了「启动时不再显示」则跳过）；
        // 预览模式不弹欢迎页（它是另一个需要点击的模态框，会挡住菜单核对）。
        if (!previewUi)
            QTimer::singleShot(0, &w, &MainWindow::maybeShowWelcomeOnStartup);

        int result = a.exec();
        g_logShutdown.store(true, std::memory_order_release);
        a.removeNativeEventFilter(&activateFilter);
#ifndef QT_NO_DEBUG
        VFP_DEBUG << "Event loop exited with result:" << result;
#endif
        return result;
    } catch (const std::exception &e) {
        qWarning() << "Exception in main:" << e.what();
        return 1;
    } catch (...) {
        qWarning() << "Unknown exception in main";
        return 1;
    }
}
